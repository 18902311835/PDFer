#include "PdfEditSession.h"

#include <QCoreApplication>
#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QSet>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4100 4611)
#endif
#include <mupdf/fitz.h>
#include <mupdf/pdf.h>
#ifdef _MSC_VER
#pragma warning(pop)
#pragma warning(disable : 4611) // fz_try/fz_catch 基于 longjmp，try 块内只放 C 指针。
#endif

namespace Reader {
namespace {

constexpr int kMaxHistorySnapshots = 20;
constexpr qsizetype kMaxHistoryBytes = 128 * 1024 * 1024;

constexpr int hiddenAnnotation = PDF_ANNOT_IS_INVISIBLE | PDF_ANNOT_IS_HIDDEN;
constexpr int lockedAnnotation = PDF_ANNOT_IS_READ_ONLY | PDF_ANNOT_IS_LOCKED_CONTENTS;
constexpr int undeletableAnnotation = lockedAnnotation | PDF_ANNOT_IS_LOCKED;

bool movableAnnotation(enum pdf_annot_type type, int flags)
{
    return (type == PDF_ANNOT_INK || type == PDF_ANNOT_FREE_TEXT)
        && !(flags & (PDF_ANNOT_IS_READ_ONLY | PDF_ANNOT_IS_LOCKED | PDF_ANNOT_IS_NO_VIEW));
}

void translateAnnotationPoints(fz_context* ctx, pdf_obj* points, fz_point delta)
{
    const int length = pdf_array_len(ctx, points);
    for (int i = 0; i + 1 < length; i += 2) {
        pdf_array_put_real(ctx, points, i, pdf_array_get_real(ctx, points, i) + delta.x);
        pdf_array_put_real(ctx, points, i + 1, pdf_array_get_real(ctx, points, i + 1) + delta.y);
    }
}

void translateAnnotation(fz_context* ctx, pdf_annot* annot, fz_point offset, qint64 now)
{
    pdf_obj* object = pdf_annot_obj(ctx, annot);
    const fz_rect rect = pdf_dict_get_rect(ctx, object, PDF_NAME(Rect));
    // Moving Rect preserves the appearance stream, including imported fonts and styling.
    pdf_dict_put_rect(ctx, object, PDF_NAME(Rect), fz_translate_rect(rect, offset.x, offset.y));
    if (pdf_annot_type(ctx, annot) == PDF_ANNOT_INK) {
        pdf_obj* strokes = pdf_dict_get(ctx, object, PDF_NAME(InkList));
        const int count = pdf_array_len(ctx, strokes);
        for (int i = 0; i < count; ++i)
            translateAnnotationPoints(ctx, pdf_array_get(ctx, strokes, i), offset);
    } else {
        translateAnnotationPoints(ctx, pdf_dict_get(ctx, object, PDF_NAME(CL)), offset);
    }
    pdf_dict_put_date(ctx, object, PDF_NAME(M), now);
}

bool recolorable(enum pdf_annot_type type)
{
    switch (type) {
    case PDF_ANNOT_HIGHLIGHT:
    case PDF_ANNOT_UNDERLINE:
    case PDF_ANNOT_STRIKE_OUT:
    case PDF_ANNOT_SQUIGGLY:
    case PDF_ANNOT_SQUARE:
    case PDF_ANNOT_CIRCLE:
    case PDF_ANNOT_INK:
    case PDF_ANNOT_LINE:
    case PDF_ANNOT_POLYGON:
    case PDF_ANNOT_POLY_LINE:
        return true;
    default:
        return false;
    }
}

int replyParent(fz_context* ctx, pdf_obj* object)
{
    if (pdf_name_eq(ctx, pdf_dict_get(ctx, object, PDF_NAME(RT)), PDF_NAME(Group)))
        return 0;
    return pdf_to_num(ctx, pdf_dict_get(ctx, object, PDF_NAME(IRT)));
}

bool listedAnnotation(fz_context* ctx, pdf_annot* annot)
{
    const int flags = pdf_annot_flags(ctx, annot);
    return pdf_annot_has_author(ctx, annot) && !(flags & hiddenAnnotation)
        && (!(flags & PDF_ANNOT_IS_NO_VIEW) || replyParent(ctx, pdf_annot_obj(ctx, annot)) > 0);
}

QColor annotationColor(fz_context* ctx, pdf_annot* annot)
{
    if (!recolorable(pdf_annot_type(ctx, annot)))
        return {};
    float components[4] = {};
    int count = 0;
    pdf_annot_color(ctx, annot, &count, components);
    for (float& component : components)
        component = std::isfinite(component) ? std::clamp(component, 0.0f, 1.0f) : 0.0f;
    switch (count) {
    case 1:
        return QColor::fromRgbF(components[0], components[0], components[0]);
    case 3:
        return QColor::fromRgbF(components[0], components[1], components[2]);
    case 4:
        return QColor::fromCmykF(components[0], components[1], components[2], components[3]).toRgb();
    default:
        return QColor(Qt::red);
    }
}

void writePdf(fz_context* ctx, void* state, const void* bytes, size_t size)
{
    auto* output = static_cast<QSaveFile*>(state);
    if (output->write(static_cast<const char*>(bytes), static_cast<qint64>(size)) !=
        static_cast<qint64>(size)) {
        fz_throw(ctx, FZ_ERROR_SYSTEM, "Writing the PDF failed");
    }
}

int64_t tellPdf(fz_context*, void* state)
{
    return static_cast<QSaveFile*>(state)->pos();
}

// 完整重写会让数字签名失效；有签名域（含未签名的空域）的文档禁止编辑。
bool hasSignatureField(fz_context* ctx, pdf_obj* fields, int depth = 0)
{
    if (depth > 64)
        return true;
    for (int i = 0; i < pdf_array_len(ctx, fields); ++i) {
        pdf_obj* field = pdf_array_get(ctx, fields, i);
        if (pdf_name_eq(ctx, pdf_dict_get(ctx, field, PDF_NAME(FT)), PDF_NAME(Sig)) ||
            hasSignatureField(ctx, pdf_dict_get(ctx, field, PDF_NAME(Kids)), depth + 1)) {
            return true;
        }
    }
    return false;
}

bool hasSignatureRestriction(fz_context* ctx, pdf_document* doc)
{
    pdf_obj* catalog = pdf_dict_get(ctx, pdf_trailer(ctx, doc), PDF_NAME(Root));
    if (!catalog)
        return true;
    return pdf_dict_get(ctx, catalog, PDF_NAME(Perms)) != nullptr ||
           pdf_to_int(ctx, pdf_dict_getp(ctx, catalog, "AcroForm/SigFlags")) != 0 ||
           hasSignatureField(ctx, pdf_dict_getp(ctx, catalog, "AcroForm/Fields"));
}

bool sameFilePath(const QString& first, const QString& second)
{
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    constexpr auto sensitivity = Qt::CaseInsensitive;
#else
    constexpr auto sensitivity = Qt::CaseSensitive;
#endif
    const QFileInfo source(first);
    const QFileInfo target(second);
    const QString canonical = source.canonicalFilePath();
    return QDir::cleanPath(source.absoluteFilePath())
               .compare(QDir::cleanPath(target.absoluteFilePath()), sensitivity) == 0
           || (!canonical.isEmpty()
               && canonical.compare(target.canonicalFilePath(), sensitivity) == 0);
}

pdf_document* openPdf(fz_context* ctx, const char* filename, const char* password,
                      int* authentication)
{
    pdf_document* document = nullptr;
    fz_var(document);
    fz_try(ctx)
    {
        document = pdf_open_document(ctx, filename);
        *authentication = pdf_authenticate_password(ctx, document, password);
        if (!*authentication)
            fz_throw(ctx, FZ_ERROR_ARGUMENT, QT_TRANSLATE_NOOP("PdfEditSession", "PDF 密码不正确或需要密码。"));
        if (pdf_count_pages(ctx, document) <= 0)
            fz_throw(ctx, FZ_ERROR_FORMAT, QT_TRANSLATE_NOOP("PdfEditSession", "PDF 没有可编辑的页面。"));
    }
    fz_catch(ctx)
    {
        pdf_drop_document(ctx, document);
        fz_rethrow(ctx);
    }
    return document;
}

bool mayCopyPages(fz_context* ctx, pdf_document* doc, int authentication)
{
    return (authentication & 4) || pdf_has_permission(ctx, doc, FZ_PERMISSION_COPY);
}

pdf_obj* explicitDestination(fz_context* ctx, pdf_document* doc, pdf_obj* dest)
{
    for (int i = 0; i < 8 && dest; ++i) {
        if (pdf_is_array(ctx, dest))
            return dest;
        if (pdf_is_dict(ctx, dest))
            dest = pdf_dict_get(ctx, dest, PDF_NAME(D));
        else if (pdf_is_name(ctx, dest) || pdf_is_string(ctx, dest))
            dest = pdf_lookup_dest(ctx, doc, dest);
        else
            break;
    }
    return nullptr;
}

struct GraftedPages
{
    pdf_document* source;
    pdf_document* target;
    int firstOutput;
    int count;
    const int* selected;

    int sourcePage(int offset) const { return selected ? selected[offset] : offset; }

    int targetPage(int destination, int linkPageOffset) const
    {
        if (destination < 0)
            return -1;
        if (!selected)
            return destination < count ? firstOutput + destination : -1;
        if (sourcePage(linkPageOffset) == destination)
            return firstOutput + linkPageOffset;
        const auto* found = std::find(selected, selected + count, destination);
        return found == selected + count ? -1 : firstOutput + int(found - selected);
    }
};

void putUriAction(fz_context* ctx, pdf_graft_map* map, pdf_document* source,
                  pdf_obj* original, pdf_obj* copy)
{
    pdf_obj* uri = pdf_dict_get(ctx, original, PDF_NAME(URI));
    pdf_obj* catalog = pdf_dict_get(ctx, pdf_trailer(ctx, source), PDF_NAME(Root));
    const char* base = pdf_to_text_string(ctx, pdf_dict_getp(ctx, catalog, "URI/Base"));
    const char* url = pdf_to_text_string(ctx, uri);
    pdf_obj* action = pdf_dict_put_dict(ctx, copy, PDF_NAME(A), 3);
    pdf_dict_put(ctx, action, PDF_NAME(S), PDF_NAME(URI));
    if (pdf_dict_get_bool(ctx, original, PDF_NAME(IsMap)))
        pdf_dict_put_bool(ctx, action, PDF_NAME(IsMap), 1);
    if (!*base || fz_is_external_link(ctx, url)) {
        pdf_dict_put_drop(ctx, action, PDF_NAME(URI), pdf_graft_mapped_object(ctx, map, uri));
        return;
    }
    bool failed = false;
    {
        const QByteArray resolved = QUrl::fromEncoded(QByteArray(base))
                                       .resolved(QUrl::fromEncoded(QByteArray(url))).toEncoded();
        fz_try(ctx)
            pdf_dict_put_text_string(ctx, action, PDF_NAME(URI), resolved.constData());
        fz_catch(ctx)
            failed = true;
    }
    if (failed)
        fz_rethrow(ctx);
}

void graftAnnotations(fz_context* ctx, pdf_graft_map* map, const GraftedPages& pages,
                      int offset, pdf_obj* fromPage, pdf_obj* toPage)
{
    pdf_obj* source = pdf_dict_get(ctx, fromPage, PDF_NAME(Annots));
    pdf_obj* annotations = nullptr;
    pdf_obj* copy = nullptr;
    fz_var(copy);
    fz_try(ctx)
    {
        for (int i = 0; i < pdf_array_len(ctx, source); ++i) {
            pdf_obj* annot = pdf_array_get(ctx, source, i);
            if (!pdf_is_dict(ctx, annot))
                continue;
            pdf_obj* subtype = pdf_dict_get(ctx, annot, PDF_NAME(Subtype));
            if (pdf_name_eq(ctx, subtype, PDF_NAME(Widget))
                || pdf_name_eq(ctx, subtype, PDF_NAME(Popup)))
                continue;

            pdf_obj* uriAction = nullptr;
            pdf_obj* dest = nullptr;
            int destinationPage = -1;
            if (pdf_name_eq(ctx, subtype, PDF_NAME(Link))) {
                pdf_obj* action = pdf_dict_get(ctx, annot, PDF_NAME(A));
                pdf_obj* kind = pdf_dict_get(ctx, action, PDF_NAME(S));
                if (pdf_name_eq(ctx, kind, PDF_NAME(URI))
                    && pdf_is_string(ctx, pdf_dict_get(ctx, action, PDF_NAME(URI)))) {
                    uriAction = action;
                } else {
                    pdf_obj* rawDest = action
                        ? (pdf_name_eq(ctx, kind, PDF_NAME(GoTo))
                               ? pdf_dict_get(ctx, action, PDF_NAME(D)) : nullptr)
                        : pdf_dict_get(ctx, annot, PDF_NAME(Dest));
                    dest = explicitDestination(ctx, pages.source, rawDest);
                    if (pdf_array_len(ctx, dest) < 2)
                        continue;
                    pdf_obj* first = pdf_array_get(ctx, dest, 0);
                    const int sourcePage = pdf_is_int(ctx, first) ? pdf_to_int(ctx, first)
                        : pdf_lookup_page_number(ctx, pages.source, first);
                    destinationPage = pages.targetPage(sourcePage, offset);
                    if (destinationPage < 0)
                        continue;
                }
            }

            // Do not traverse references back to the old page tree or other annotations.
            copy = pdf_new_dict(ctx, pages.target, pdf_dict_len(ctx, annot));
            for (int k = 0; k < pdf_dict_len(ctx, annot); ++k) {
                pdf_obj* key = pdf_dict_get_key(ctx, annot, k);
                if (key == PDF_NAME(P) || key == PDF_NAME(Popup) || key == PDF_NAME(Parent)
                    || key == PDF_NAME(IRT) || key == PDF_NAME(A) || key == PDF_NAME(AA)
                    || key == PDF_NAME(Dest))
                    continue;
                pdf_dict_put_drop(ctx, copy, key,
                    pdf_graft_mapped_object(ctx, map, pdf_dict_get_val(ctx, annot, k)));
            }
            pdf_dict_put(ctx, copy, PDF_NAME(P), toPage);
            if (uriAction) {
                putUriAction(ctx, map, pages.source, uriAction, copy);
            } else if (destinationPage >= 0) {
                const int length = pdf_array_len(ctx, dest);
                pdf_obj* mapped = pdf_dict_put_array(ctx, copy, PDF_NAME(Dest), length);
                pdf_array_push(ctx, mapped, pdf_lookup_page_obj(ctx, pages.target, destinationPage));
                for (int j = 1; j < length; ++j)
                    pdf_array_push_drop(ctx, mapped,
                        pdf_graft_mapped_object(ctx, map, pdf_array_get(ctx, dest, j)));
            }
            if (!annotations)
                annotations = pdf_dict_put_array(ctx, toPage, PDF_NAME(Annots), 4);
            pdf_array_push_drop(ctx, annotations, pdf_add_object(ctx, pages.target, copy));
            pdf_drop_obj(ctx, copy);
            copy = nullptr;
        }
    }
    fz_always(ctx)
        pdf_drop_obj(ctx, copy);
    fz_catch(ctx)
        fz_rethrow(ctx);
}

void graftPages(fz_context* ctx, pdf_document* target, int atPage, pdf_document* source,
                int count, const int* selected = nullptr)
{
    pdf_graft_map* map = nullptr;
    fz_var(map);
    fz_try(ctx)
    {
        map = pdf_new_graft_map(ctx, target);
        const GraftedPages pages{source, target, atPage, count, selected};
        for (int i = 0; i < count; ++i) {
            pdf_graft_mapped_page(ctx, map, atPage + i, source, pages.sourcePage(i));
        }
        for (int i = 0; i < count; ++i) {
            pdf_obj* from = pdf_lookup_page_obj(ctx, source, pages.sourcePage(i));
            pdf_obj* to = pdf_lookup_page_obj(ctx, target, atPage + i);
            if (pdf_obj* group = pdf_dict_get(ctx, from, PDF_NAME(Group)))
                pdf_dict_put_drop(ctx, to, PDF_NAME(Group), pdf_graft_mapped_object(ctx, map, group));
            graftAnnotations(ctx, map, pages, i, from, to);
        }
    }
    fz_always(ctx)
        pdf_drop_graft_map(ctx, map);
    fz_catch(ctx)
        fz_rethrow(ctx);
}

fz_point toFitz(const QPointF& point)
{
    return fz_make_point(static_cast<float>(point.x()), static_cast<float>(point.y()));
}

QByteArray encodeImage(const QImage& image, QString* error)
{
    if (image.isNull() || qint64(image.width()) * image.height() > 16'000'000) {
        *error = QCoreApplication::translate("PdfEditSession", "图像无效或超过 1600 万像素。");
        return {};
    }
    QByteArray png;
    QBuffer buffer(&png);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG")) {
        *error = QCoreApplication::translate("PdfEditSession", "无法编码图像。");
        return {};
    }
    return png;
}

} // namespace

PdfEditSession::~PdfEditSession()
{
    if (m_ctx) {
        pdf_drop_document(m_ctx, m_doc);
        fz_drop_context(m_ctx);
    }
}

void PdfEditSession::closeDocument()
{
    if (m_doc) {
        pdf_drop_document(m_ctx, m_doc);
        m_doc = nullptr;
    }
}

bool PdfEditSession::open(const QString& path, const QString& password, QString* error,
                          bool keepSourceInMemory, bool* passwordRequired)
{
    error->clear();
    if (passwordRequired)
        *passwordRequired = false;
    if (m_ctx) {
        *error = QCoreApplication::translate("PdfEditSession", "请为每个文档创建独立的编辑会话。");
        return false;
    }

    if (keepSourceInMemory) {
        QFile input(path);
        if (!input.open(QIODevice::ReadOnly)) {
            *error = input.errorString();
            return false;
        }
        m_sourceData = input.readAll();
        if (input.error() != QFileDevice::NoError) {
            *error = input.errorString();
            return false;
        }
    }

    m_ctx = fz_new_context(nullptr, nullptr, 64 * 1024 * 1024);
    if (!m_ctx) {
        *error = QCoreApplication::translate("PdfEditSession", "无法初始化 PDF 编辑引擎。");
        return false;
    }

    const QByteArray filename = QFileInfo(path).absoluteFilePath().toUtf8();
    const QByteArray passwordBytes = password.toUtf8();

    fz_stream* stream = nullptr;
    int authentication = -1;
    fz_var(stream);
    fz_var(authentication);
    fz_try(m_ctx)
    {
        fz_register_document_handlers(m_ctx);
        if (keepSourceInMemory) {
            stream = fz_open_memory(m_ctx,
                reinterpret_cast<const unsigned char*>(m_sourceData.constData()),
                static_cast<size_t>(m_sourceData.size()));
            m_doc = pdf_open_document_with_stream(m_ctx, stream);
            authentication = pdf_authenticate_password(m_ctx, m_doc, passwordBytes.constData());
            if (!authentication)
                fz_throw(m_ctx, FZ_ERROR_ARGUMENT, QT_TRANSLATE_NOOP("PdfEditSession", "PDF 密码不正确或需要密码。"));
            if (pdf_count_pages(m_ctx, m_doc) <= 0)
                fz_throw(m_ctx, FZ_ERROR_FORMAT, QT_TRANSLATE_NOOP("PdfEditSession", "PDF 没有可编辑的页面。"));
        } else {
            m_doc = openPdf(m_ctx, filename.constData(), passwordBytes.constData(), &authentication);
        }
        const bool restricted = hasSignatureRestriction(m_ctx, m_doc);
        const bool owner = authentication & 4;
        m_canEdit = !restricted && (owner || pdf_has_permission(m_ctx, m_doc, FZ_PERMISSION_EDIT));
        m_canAnnotate =
            !restricted && (owner || pdf_has_permission(m_ctx, m_doc, FZ_PERMISSION_ANNOTATE));
        m_canExtract = mayCopyPages(m_ctx, m_doc, authentication);
    }
    fz_always(m_ctx)
    {
        fz_drop_stream(m_ctx, stream);
    }
    fz_catch(m_ctx)
    {
        if (passwordRequired)
            *passwordRequired = authentication == 0;
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        closeDocument();
        fz_drop_context(m_ctx);
        m_ctx = nullptr;
        return false;
    }

    m_path = QFileInfo(path).absoluteFilePath();
    m_workingPath = m_path;
    m_password = password;

    return true;
}

int PdfEditSession::pageCount() const
{
    if (!m_ctx || !m_doc)
        return 0;
    return pdf_count_pages(m_ctx, m_doc);
}

QByteArray PdfEditSession::documentBytes(QString* error)
{
    error->clear();
    if (!m_doc) {
        *error = QCoreApplication::translate("PdfEditSession", "没有打开的文档。");
        return {};
    }
    if (!m_documentBytes.isEmpty())
        return m_documentBytes;

    fz_buffer* buffer = nullptr;
    fz_output* output = nullptr;

    // 快照保留原加密：PDF_ENCRYPT_NONE 会把内存 trailer 里的 /Encrypt 删掉，
    // 之后的 saveCopy（KEEP）就会写出未加密的副本。快照只在内存里，
    // 撤销时用会话记住的原密码重新认证即可。
    pdf_write_options options = pdf_default_write_options;
    options.do_encrypt = PDF_ENCRYPT_KEEP;

    fz_var(buffer);
    fz_var(output);
    fz_try(m_ctx)
    {
        buffer = fz_new_buffer(m_ctx, 64 * 1024);
        output = fz_new_output_with_buffer(m_ctx, buffer);
        pdf_write_document(m_ctx, m_doc, output, &options);
        fz_close_output(m_ctx, output);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        fz_drop_output(m_ctx, output);
        fz_drop_buffer(m_ctx, buffer);
        return {};
    }
    fz_drop_output(m_ctx, output);

    unsigned char* data = nullptr;
    const size_t size = fz_buffer_storage(m_ctx, buffer, &data);
    m_documentBytes = QByteArray(reinterpret_cast<const char*>(data), static_cast<qsizetype>(size));
    fz_drop_buffer(m_ctx, buffer);
    return m_documentBytes;
}

bool PdfEditSession::snapshot(QString* error)
{
    const QByteArray bytes = documentBytes(error);
    if (bytes.isEmpty())
        return false;
    m_undo.append({m_revision, bytes});
    return true;
}

bool PdfEditSession::undo(QString* error)
{
    error->clear();
    if (m_undo.isEmpty()) {
        *error = QCoreApplication::translate("PdfEditSession", "没有可撤销的操作。");
        return false;
    }

    return stepHistory(m_undo, m_redo, error);
}

bool PdfEditSession::redo(QString* error)
{
    error->clear();
    if (m_redo.isEmpty()) {
        *error = QCoreApplication::translate("PdfEditSession", "没有可重做的操作。");
        return false;
    }
    return stepHistory(m_redo, m_undo, error);
}

bool PdfEditSession::stepHistory(QVector<Snapshot>& from, QVector<Snapshot>& to, QString* error)
{
    const Snapshot current{m_revision, documentBytes(error)};
    // Undo must still recover a valid snapshot if the current edit cannot serialize.
    if ((current.bytes.isEmpty() && &from != &m_undo) || !restoreSnapshot(from.constLast(), error))
        return false;
    from.removeLast();
    if (current.bytes.isEmpty()) {
        to.clear();
        error->clear();
        return true;
    }
    to.append(current);
    trimHistory(to);
    return true;
}

bool PdfEditSession::restoreSnapshot(const Snapshot& snapshot, QString* error)
{
    const QByteArray& snapshotData = snapshot.bytes;
    const QByteArray password = m_password.toUtf8();
    fz_stream* stream = nullptr;
    pdf_document* document = nullptr;
    fz_var(stream);
    fz_var(document);
    fz_try(m_ctx)
    {
        stream = fz_open_memory(m_ctx,
            reinterpret_cast<const unsigned char*>(snapshotData.constData()),
            static_cast<size_t>(snapshotData.size()));
        document = pdf_open_document_with_stream(m_ctx, stream);
        if ((!password.isEmpty() || pdf_needs_password(m_ctx, document)) &&
            !pdf_authenticate_password(m_ctx, document, password.constData())) {
            fz_throw(m_ctx, FZ_ERROR_ARGUMENT, QT_TRANSLATE_NOOP("PdfEditSession", "快照密码不正确。"));
        }
        if (pdf_count_pages(m_ctx, document) <= 0)
            fz_throw(m_ctx, FZ_ERROR_FORMAT, QT_TRANSLATE_NOOP("PdfEditSession", "快照中没有页面。"));
    }
    fz_always(m_ctx)
    {
        fz_drop_stream(m_ctx, stream);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        pdf_drop_document(m_ctx, document);
        return false;
    }

    pdf_drop_document(m_ctx, m_doc);
    m_doc = document;
    m_sourceData = snapshotData;
    m_revision = snapshot.revision;
    m_documentBytes = snapshotData;
    return true;
}

void PdfEditSession::rollBackMutation(QString* error)
{
    QString rollbackError;
    if (restoreSnapshot(m_undo.constLast(), &rollbackError)) {
        m_undo.removeLast();
    } else {
        finishMutation();
        *error += QCoreApplication::translate("PdfEditSession", "\n无法恢复编辑会话：") + rollbackError;
    }
}

void PdfEditSession::trimHistory(QVector<Snapshot>& preferred)
{
    qsizetype bytes = 0;
    for (const auto& snapshot : std::as_const(m_undo))
        bytes += snapshot.bytes.size();
    for (const auto& snapshot : std::as_const(m_redo))
        bytes += snapshot.bytes.size();
    auto& other = &preferred == &m_undo ? m_redo : m_undo;
    qsizetype count = m_undo.size() + m_redo.size();
    while (count > 1 && (count > kMaxHistorySnapshots || bytes > kMaxHistoryBytes)) {
        auto& oldest = other.isEmpty() ? preferred : other;
        bytes -= oldest.constFirst().bytes.size();
        oldest.removeFirst();
        --count;
    }
}

void PdfEditSession::finishMutation()
{
    m_redo.clear();
    trimHistory(m_undo);
    m_revision = ++m_nextRevision;
    m_documentBytes.clear();
}

bool PdfEditSession::preparePageEdit(QList<int>& pages, QString* error) const
{
    error->clear();
    if (!m_canEdit) {
        *error = QCoreApplication::translate("PdfEditSession", "文档限制了页面编辑。");
        return false;
    }
    if (pages.isEmpty()) {
        *error = QCoreApplication::translate("PdfEditSession", "没有选择要编辑的页面。");
        return false;
    }
    std::sort(pages.begin(), pages.end());
    if (pages.constFirst() < 0 || pages.constLast() >= pageCount()) {
        *error = QCoreApplication::translate("PdfEditSession", "页码超出范围。");
        return false;
    }
    pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
    return true;
}

bool PdfEditSession::rotatePage(int page, int degrees, QString* error)
{
    return rotatePages({page}, degrees, error);
}

bool PdfEditSession::rotatePages(const QList<int>& selected, int degrees, QString* error)
{
    QList<int> pages = selected;
    if (!preparePageEdit(pages, error))
        return false;
    if (degrees % 90 != 0) {
        *error = QCoreApplication::translate("PdfEditSession", "旋转角度必须是 90 度的倍数。");
        return false;
    }
    const int turn = degrees % 360;
    if (turn == 0)
        return true;
    if (!snapshot(error))
        return false;
    fz_var(turn);
    fz_try(m_ctx)
    {
        for (const int page : std::as_const(pages)) {
            pdf_obj* object = pdf_lookup_page_obj(m_ctx, m_doc, page);
            const int rotation = pdf_dict_get_inheritable_int(m_ctx, object, PDF_NAME(Rotate));
            pdf_dict_put_int(m_ctx, object, PDF_NAME(Rotate),
                             ((rotation % 360 + turn) % 360 + 360) % 360);
        }
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        rollBackMutation(error);
        return false;
    }
    finishMutation();
    return true;
}

bool PdfEditSession::deletePage(int page, QString* error)
{
    return deletePages({page}, error);
}

bool PdfEditSession::deletePages(const QList<int>& selected, QString* error)
{
    QList<int> pages = selected;
    if (!preparePageEdit(pages, error))
        return false;
    if (pages.size() == pageCount()) {
        *error = QCoreApplication::translate("PdfEditSession", "至少要保留一页。");
        return false;
    }
    if (!snapshot(error))
        return false;
    fz_try(m_ctx)
    {
        for (auto i = pages.crbegin(); i != pages.crend(); ++i)
            pdf_delete_page(m_ctx, m_doc, *i);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        rollBackMutation(error);
        return false;
    }
    finishMutation();
    return true;
}

bool PdfEditSession::movePage(int from, int to, QString* error)
{
    if (to < 0 || to >= pageCount()) {
        *error = QCoreApplication::translate("PdfEditSession", "页码超出范围。");
        return false;
    }
    return movePages({from}, to > from ? to + 1 : to, error);
}

bool PdfEditSession::movePages(const QList<int>& selected, int beforePage, QString* error)
{
    QList<int> pages = selected;
    if (!preparePageEdit(pages, error))
        return false;
    const int count = pageCount();
    if (beforePage < 0 || beforePage > count) {
        *error = QCoreApplication::translate("PdfEditSession", "移动位置超出范围。");
        return false;
    }
    const int size = static_cast<int>(pages.size());
    const int firstOutput = beforePage
        - int(std::lower_bound(pages.cbegin(), pages.cend(), beforePage) - pages.cbegin());
    if (pages.constFirst() == firstOutput && pages.constLast() == firstOutput + size - 1)
        return true;
    if (!snapshot(error))
        return false;

    QVector<pdf_obj*> objects(size, nullptr);
    pdf_obj** refs = objects.data();
    fz_try(m_ctx)
    {
        // Keep the original page objects so bookmarks, links and annotations still refer to them.
        for (int i = 0; i < size; ++i) {
            pdf_obj* page = pdf_lookup_page_obj(m_ctx, m_doc, pages.at(i));
            refs[i] = pdf_keep_obj(m_ctx, page);
            pdf_flatten_inheritable_page_items(m_ctx, page);
            if (!pdf_dict_get(m_ctx, page, PDF_NAME(MediaBox)))
                pdf_dict_put_rect(m_ctx, page, PDF_NAME(MediaBox), fz_make_rect(0, 0, 612, 792));
            if (!pdf_dict_get(m_ctx, page, PDF_NAME(CropBox)))
                pdf_dict_put(m_ctx, page, PDF_NAME(CropBox),
                             pdf_dict_get(m_ctx, page, PDF_NAME(MediaBox)));
            if (!pdf_dict_get(m_ctx, page, PDF_NAME(Rotate)))
                pdf_dict_put_int(m_ctx, page, PDF_NAME(Rotate), 0);
            if (!pdf_dict_get(m_ctx, page, PDF_NAME(Resources)))
                pdf_dict_put_dict(m_ctx, page, PDF_NAME(Resources), 0);
        }
        for (auto i = pages.crbegin(); i != pages.crend(); ++i)
            pdf_delete_page(m_ctx, m_doc, *i);
        for (int i = 0; i < size; ++i)
            pdf_insert_page(m_ctx, m_doc, firstOutput + i, refs[i]);
    }
    fz_always(m_ctx)
    {
        for (int i = 0; i < size; ++i)
            pdf_drop_obj(m_ctx, refs[i]);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        rollBackMutation(error);
        return false;
    }

    finishMutation();
    return true;
}

bool PdfEditSession::insertBlankPage(int beforePage, const QSizeF& size, QString* error)
{
    error->clear();
    if (!m_canEdit) {
        *error = QCoreApplication::translate("PdfEditSession", "文档限制了页面编辑。");
        return false;
    }
    if (beforePage < 0 || beforePage > pageCount() || !std::isfinite(size.width())
        || !std::isfinite(size.height()) || size.width() < 1 || size.height() < 1
        || size.width() > std::numeric_limits<float>::max()
        || size.height() > std::numeric_limits<float>::max()) {
        *error = QCoreApplication::translate("PdfEditSession", "空白页的位置或尺寸无效。");
        return false;
    }
    if (!snapshot(error))
        return false;
    pdf_obj* page = nullptr;
    fz_var(page);
    fz_try(m_ctx)
    {
        const fz_rect box = fz_make_rect(0, 0, float(size.width()), float(size.height()));
        page = pdf_add_page(m_ctx, m_doc, box, 0, nullptr, nullptr);
        pdf_dict_put_rect(m_ctx, page, PDF_NAME(CropBox), box);
        pdf_insert_page(m_ctx, m_doc, beforePage, page);
    }
    fz_always(m_ctx)
        pdf_drop_obj(m_ctx, page);
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        rollBackMutation(error);
        return false;
    }
    finishMutation();
    return true;
}

bool PdfEditSession::insertPdf(const QString& otherPath, const QString& otherPassword,
                               int atPage, QString* error)
{
    error->clear();
    if (!m_canEdit) {
        *error = QCoreApplication::translate("PdfEditSession", "文档限制了页面编辑。");
        return false;
    }
    if (atPage < 0 || atPage > pageCount()) {
        *error = QCoreApplication::translate("PdfEditSession", "插入位置超出范围。");
        return false;
    }

    const QByteArray filename = QFileInfo(otherPath).absoluteFilePath().toUtf8();
    const QByteArray passwordBytes = otherPassword.toUtf8();

    pdf_document* other = nullptr;
    int otherPages = 0;
    int mayCopy = 0;
    fz_var(other);
    fz_var(otherPages);
    fz_var(mayCopy);
    fz_try(m_ctx)
    {
        int authentication = 0;
        other = openPdf(m_ctx, filename.constData(), passwordBytes.constData(), &authentication);
        mayCopy = mayCopyPages(m_ctx, other, authentication);
        otherPages = pdf_count_pages(m_ctx, other);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        pdf_drop_document(m_ctx, other);
        return false;
    }

    // Like mergePdfs, reject permissions after leaving MuPDF's longjmp scope.
    if (!mayCopy) {
        pdf_drop_document(m_ctx, other);
        *error = QCoreApplication::translate("PdfEditSession", "被插入的 PDF 禁止复制页面。");
        return false;
    }
    if (!snapshot(error)) {
        pdf_drop_document(m_ctx, other);
        return false;
    }

    fz_try(m_ctx)
        graftPages(m_ctx, m_doc, atPage, other, otherPages);
    fz_always(m_ctx)
        pdf_drop_document(m_ctx, other);
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        rollBackMutation(error);
        return false;
    }

    finishMutation();
    return true;
}

bool PdfEditSession::cropPage(int page, float left, float top, float right, float bottom,
                              QString* error)
{
    return cropPages({page}, left, top, right, bottom, error);
}

bool PdfEditSession::cropPages(const QList<int>& selected, float left, float top, float right,
                              float bottom, QString* error)
{
    QList<int> pages = selected;
    if (!preparePageEdit(pages, error))
        return false;
    if (!std::isfinite(left) || !std::isfinite(top) || !std::isfinite(right)
        || !std::isfinite(bottom) || left < 0 || top < 0 || right < 0 || bottom < 0) {
        *error = QCoreApplication::translate("PdfEditSession", "裁剪边距必须是非负数。");
        return false;
    }
    if (left == 0 && top == 0 && right == 0 && bottom == 0)
        return true;

    QVector<fz_rect> crops(pages.size());
    int tooSmall = 0;
    fz_var(tooSmall);
    fz_try(m_ctx)
    {
        for (qsizetype i = 0; i < pages.size(); ++i) {
            pdf_obj* object = pdf_lookup_page_obj(m_ctx, m_doc, pages.at(i));
            fz_rect paper;
            fz_matrix pdfToPage;
            pdf_page_obj_transform(m_ctx, object, &paper, &pdfToPage);
            const fz_rect visible = fz_transform_rect(paper, pdfToPage);
            const fz_rect crop = fz_make_rect(visible.x0 + left, visible.y0 + top,
                                            visible.x1 - right, visible.y1 - bottom);
            if (crop.x1 - crop.x0 < 1.0f || crop.y1 - crop.y0 < 1.0f) {
                tooSmall = pages.at(i) + 1;
                fz_throw(m_ctx, FZ_ERROR_ARGUMENT, "Page would be too small after cropping.");
            }
            crops[i] = fz_transform_rect(crop, fz_invert_matrix(pdfToPage));
        }
    }
    fz_catch(m_ctx)
    {
        *error = tooSmall ? QCoreApplication::translate("PdfEditSession", "第 %1 页裁剪后过小。").arg(tooSmall)
                          : QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        return false;
    }
    if (!snapshot(error))
        return false;
    fz_try(m_ctx)
    {
        for (qsizetype i = 0; i < pages.size(); ++i) {
            pdf_obj* object = pdf_lookup_page_obj(m_ctx, m_doc, pages.at(i));
            pdf_dict_put_rect(m_ctx, object, PDF_NAME(CropBox), crops.at(i));
        }
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        rollBackMutation(error);
        return false;
    }
    finishMutation();
    return true;
}

bool PdfEditSession::extractPages(const QList<int>& pages, const QString& destination,
                                  QString* error)
{
    error->clear();
    if (pages.isEmpty()) {
        *error = QCoreApplication::translate("PdfEditSession", "没有选择要提取的页面。");
        return false;
    }
    for (const int page : pages) {
        if (page < 0 || page >= pageCount()) {
            *error = QCoreApplication::translate("PdfEditSession", "页码超出范围。");
            return false;
        }
    }

    if (!m_canExtract) {
        *error = QCoreApplication::translate("PdfEditSession", "该 PDF 禁止复制页面。");
        return false;
    }
    if (sameFilePath(m_path, destination) || sameFilePath(m_workingPath, destination)) {
        *error = QCoreApplication::translate("PdfEditSession", "提取页面不能覆盖当前文档或源 PDF。");
        return false;
    }

    pdf_document* target = nullptr;
    const int* selected = pages.constData();
    fz_var(target);
    fz_try(m_ctx)
    {
        target = pdf_create_document(m_ctx);
        graftPages(m_ctx, target, 0, m_doc, static_cast<int>(pages.size()), selected);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        pdf_drop_document(m_ctx, target);
        return false;
    }

    const bool saved = writeDocument(destination, target, false, error);
    pdf_drop_document(m_ctx, target);
    return saved;
}

bool PdfEditSession::mergePdfs(const QList<MergeInput>& inputs, const QString& destination,
                               QString* error)
{
    error->clear();
    if (inputs.size() < 2) {
        *error = QCoreApplication::translate("PdfEditSession", "请选择至少两个 PDF。");
        return false;
    }
    for (const MergeInput& input : inputs) {
        if (sameFilePath(input.path, destination)) {
            *error = QCoreApplication::translate("PdfEditSession", "合并输出不能覆盖任何输入 PDF。");
            return false;
        }
    }

    PdfEditSession job;
    job.m_ctx = fz_new_context(nullptr, nullptr, 64 * 1024 * 1024);
    fz_context* ctx = job.m_ctx;
    if (!ctx) {
        *error = QCoreApplication::translate("PdfEditSession", "无法初始化 PDF 编辑引擎。");
        return false;
    }

    fz_try(ctx)
    {
        fz_register_document_handlers(ctx);
        job.m_doc = pdf_create_document(ctx);
    }
    fz_catch(ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(ctx));
        return false;
    }

    for (const MergeInput& input : inputs) {
        const QByteArray path = QFileInfo(input.path).absoluteFilePath().toUtf8();
        const QByteArray password = input.password.toUtf8();
        pdf_document* source = nullptr;
        int authentication = 0;
        int mayCopy = 0;
        fz_var(source);
        fz_var(mayCopy);
        fz_try(ctx)
        {
            source = openPdf(ctx, path.constData(), password.constData(), &authentication);
            mayCopy = mayCopyPages(ctx, source, authentication);
        }
        fz_catch(ctx)
        {
            pdf_drop_document(ctx, source);
            *error = QFileInfo(input.path).fileName() + QStringLiteral("：")
                     + QCoreApplication::translate("PdfEditSession", fz_caught_message(ctx));
            return false;
        }

        if (!mayCopy) {
            pdf_drop_document(ctx, source);
            *error = QFileInfo(input.path).fileName() + QStringLiteral("：")
                     + QCoreApplication::translate("PdfEditSession", "该 PDF 禁止复制页面。");
            return false;
        }

        fz_try(ctx)
        {
            graftPages(ctx, job.m_doc, pdf_count_pages(ctx, job.m_doc), source,
                       pdf_count_pages(ctx, source));
        }
        fz_always(ctx)
            pdf_drop_document(ctx, source);
        fz_catch(ctx)
        {
            *error = QFileInfo(input.path).fileName() + QStringLiteral("：")
                     + QCoreApplication::translate("PdfEditSession", fz_caught_message(ctx));
            return false;
        }
    }
    return job.writeDocument(destination, job.m_doc, false, error);
}

bool PdfEditSession::mapQtQuadsToPdf(int page, const QList<QPolygonF>& quads,
                                     QVector<QPolygonF>* pdfQuads, QString* error) const
{
    error->clear();
    pdfQuads->clear();
    if (!m_ctx || !m_doc || page < 0 || page >= pageCount()) {
        *error = QCoreApplication::translate("PdfEditSession", "页码超出范围。");
        return false;
    }

    pdf_page* pdfPage = nullptr;
    // MuPDF 的矩阵将 PDF 用户空间映射到显示坐标，反转后可保存选区。
    fz_matrix pageToPdf = fz_identity;
    bool ok = true;
    fz_var(pdfPage);
    fz_try(m_ctx)
    {
        pdfPage = pdf_load_page(m_ctx, m_doc, page);
        fz_rect mediabox = fz_empty_rect;
        pdf_page_transform(m_ctx, pdfPage, &mediabox, &pageToPdf);
        pageToPdf = fz_invert_matrix(pageToPdf);
    }
    fz_always(m_ctx)
    {
        pdf_drop_page(m_ctx, pdfPage);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        ok = false;
    }
    if (!ok)
        return false;

    for (const QPolygonF& polygon : quads) {
        const QRectF box = polygon.boundingRect();
        if (box.isEmpty())
            continue;

        const QPointF corners[4] = {box.topLeft(), box.topRight(), box.bottomRight(),
                                    box.bottomLeft()};
        QPolygonF mapped;
        for (const QPointF& corner : corners) {
            const fz_point point =
                fz_transform_point(fz_make_point(static_cast<float>(corner.x()),
                                                 static_cast<float>(corner.y())),
                                   pageToPdf);
            mapped.append(QPointF(point.x, point.y));
        }
        pdfQuads->append(mapped);
    }

    if (pdfQuads->isEmpty()) {
        *error = QCoreApplication::translate("PdfEditSession", "没有可标注的选区。");
        return false;
    }
    return true;
}

bool PdfEditSession::addMarkup(int page, const QVector<QPolygonF>& quads, Markup type,
                               const QColor& color, double opacity, const QString& contents,
                               const QString& author, QString* error)
{
    error->clear();
    if (!m_canAnnotate) {
        *error = QCoreApplication::translate("PdfEditSession", "文档限制了批注，或含有签名字段。");
        return false;
    }
    if (page < 0 || page >= pageCount()) {
        *error = QCoreApplication::translate("PdfEditSession", "页码超出范围。");
        return false;
    }
    if (quads.isEmpty()) {
        *error = QCoreApplication::translate("PdfEditSession", "没有可标注的选区。");
        return false;
    }
    if (!snapshot(error))
        return false;

    const QByteArray text = contents.toUtf8();
    const QByteArray authorBytes = author.toUtf8();
    const float rgb[3] = {static_cast<float>(color.redF()), static_cast<float>(color.greenF()),
                          static_cast<float>(color.blueF())};
    const qint64 timestamp = QDateTime::currentSecsSinceEpoch();

    pdf_page* pdfPage = nullptr;
    pdf_annot* annot = nullptr;
    fz_var(pdfPage);
    fz_var(annot);
    fz_try(m_ctx)
    {
        pdfPage = pdf_load_page(m_ctx, m_doc, page);
        enum pdf_annot_type subtype = PDF_ANNOT_HIGHLIGHT;
        switch (type) {
        case Markup::Highlight: break;
        case Markup::Underline: subtype = PDF_ANNOT_UNDERLINE; break;
        case Markup::StrikeOut: subtype = PDF_ANNOT_STRIKE_OUT; break;
        case Markup::Squiggly: subtype = PDF_ANNOT_SQUIGGLY; break;
        }
        annot = pdf_create_annot(m_ctx, pdfPage, subtype);
        fz_matrix pdfToPage;
        pdf_page_transform(m_ctx, pdfPage, nullptr, &pdfToPage);
        for (const QPolygonF& polygon : quads) {
            if (polygon.size() != 4)
                fz_throw(m_ctx, FZ_ERROR_ARGUMENT, QT_TRANSLATE_NOOP("PdfEditSession", "批注四边形无效。"));
            const fz_quad quad = {toFitz(polygon[0]), toFitz(polygon[1]),
                                  toFitz(polygon[3]), toFitz(polygon[2])};
            pdf_add_annot_quad_point(m_ctx, annot, fz_transform_quad(quad, pdfToPage));
        }
        pdf_set_annot_color(m_ctx, annot, 3, rgb);
        pdf_set_annot_opacity(m_ctx, annot, static_cast<float>(std::clamp(opacity, 0.0, 1.0)));
        if (!text.isEmpty())
            pdf_set_annot_contents(m_ctx, annot, text.constData());
        if (!authorBytes.isEmpty())
            pdf_set_annot_author(m_ctx, annot, authorBytes.constData());
        pdf_set_annot_creation_date(m_ctx, annot, timestamp);
        pdf_set_annot_modification_date(m_ctx, annot, timestamp);
        pdf_update_annot(m_ctx, annot);
    }
    fz_always(m_ctx)
    {
        pdf_drop_annot(m_ctx, annot);
        pdf_drop_page(m_ctx, pdfPage);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        rollBackMutation(error);
        return false;
    }

    finishMutation();
    return true;
}

bool PdfEditSession::addFreeText(int page, const QRectF& rect, const QString& text,
                                 const QColor& color, float fontSize, QString* error)
{
    if (text.trimmed().isEmpty() || text.contains(QChar::Null) || !color.isValid()
        || !std::isfinite(fontSize) || fontSize < 6 || fontSize > 96) {
        *error = QCoreApplication::translate("PdfEditSession", "请输入批注内容、有效颜色和 6 至 96 点的字号。");
        return false;
    }
    return addPlacedAnnotation(page, rect, text.toUtf8(), color, fontSize, {}, error);
}

bool PdfEditSession::addStamp(int page, const QRectF& rect, const QImage& image, QString* error)
{
    const QByteArray png = encodeImage(image, error);
    return !png.isEmpty() && addPlacedAnnotation(page, rect, {}, Qt::red, 0, png, error);
}

bool PdfEditSession::validatePlacement(int page, const QRectF& rect, QString* error) const
{
    error->clear();
    if (!std::isfinite(rect.x()) || !std::isfinite(rect.y()) || !std::isfinite(rect.width())
        || !std::isfinite(rect.height()) || rect.isEmpty()) {
        *error = QCoreApplication::translate("PdfEditSession", "放置区域无效。");
        return false;
    }
    const QSizeF size = pageSize(page, error);
    if (!error->isEmpty())
        return false;
    if (!QRectF(QPointF(), size).contains(rect)) {
        *error = QCoreApplication::translate("PdfEditSession", "放置区域必须完整位于页面内。");
        return false;
    }
    return true;
}

bool PdfEditSession::addPageImage(int page, const QRectF& rect, const QImage& image,
                                  QString* error)
{
    if (!m_canEdit) {
        *error = QCoreApplication::translate("PdfEditSession", "文档限制了页面编辑。");
        return false;
    }
    if (!validatePlacement(page, rect, error))
        return false;
    const QByteArray png = encodeImage(image, error);
    if (png.isEmpty() || !snapshot(error))
        return false;

    fz_image* native = nullptr;
    fz_buffer* pngData = nullptr;
    fz_buffer* prefix = nullptr;
    fz_buffer* suffix = nullptr;
    pdf_obj* resources = nullptr;
    pdf_obj* contents = nullptr;
    fz_var(native);
    fz_var(pngData);
    fz_var(prefix);
    fz_var(suffix);
    fz_var(resources);
    fz_var(contents);
    fz_try(m_ctx)
    {
        pdf_obj* object = pdf_lookup_page_obj(m_ctx, m_doc, page);
        pdf_obj* inherited = pdf_dict_get_inheritable(m_ctx, object, PDF_NAME(Resources));
        resources = pdf_is_dict(m_ctx, inherited) ? pdf_copy_dict(m_ctx, inherited)
                                                   : pdf_new_dict(m_ctx, m_doc, 1);
        pdf_obj* xobjects = pdf_dict_get(m_ctx, resources, PDF_NAME(XObject));
        if (pdf_is_dict(m_ctx, xobjects))
            pdf_dict_put_drop(m_ctx, resources, PDF_NAME(XObject), pdf_copy_dict(m_ctx, xobjects));
        else
            pdf_dict_put_dict(m_ctx, resources, PDF_NAME(XObject), 1);
        xobjects = pdf_dict_get(m_ctx, resources, PDF_NAME(XObject));
        char name[40];
        int suffixNumber = 1;
        do {
            fz_snprintf(name, sizeof(name), "PDFerImage%d", suffixNumber++);
        } while (pdf_dict_gets(m_ctx, xobjects, name));
        pngData = fz_new_buffer_from_copied_data(m_ctx,
            reinterpret_cast<const unsigned char*>(png.constData()), png.size());
        native = fz_new_image_from_buffer(m_ctx, pngData);
        pdf_dict_puts_drop(m_ctx, xobjects, name, pdf_add_image(m_ctx, m_doc, native));

        fz_rect box;
        fz_matrix pdfToPage;
        pdf_page_obj_transform(m_ctx, object, &box, &pdfToPage);
        const fz_matrix placement = fz_make_matrix(rect.width(), 0, 0, -rect.height(),
                                                   rect.left(), rect.bottom());
        const fz_matrix matrix = fz_concat(placement, fz_invert_matrix(pdfToPage));
        pdf_obj* existing = pdf_dict_get(m_ctx, object, PDF_NAME(Contents));
        const int streams = pdf_array_len(m_ctx, existing);
        contents = pdf_new_array(m_ctx, m_doc, streams + 3);
        suffix = fz_new_buffer(m_ctx, 120);
        if (streams || pdf_is_stream(m_ctx, existing)) {
            // Isolate transforms and clipping in the original page content.
            prefix = fz_new_buffer_from_copied_data(m_ctx,
                reinterpret_cast<const unsigned char*>("q\n"), 2);
            pdf_array_push_drop(m_ctx, contents, pdf_add_stream(m_ctx, m_doc, prefix, nullptr, 0));
            if (streams) {
                for (int i = 0; i < streams; ++i)
                    pdf_array_push(m_ctx, contents, pdf_array_get(m_ctx, existing, i));
            } else {
                pdf_array_push(m_ctx, contents, existing);
            }
            fz_append_string(m_ctx, suffix, "\nQ\n");
        }
        fz_append_printf(m_ctx, suffix, "q\n%M cm\n/%s Do\nQ\n", &matrix, name);
        pdf_array_push_drop(m_ctx, contents, pdf_add_stream(m_ctx, m_doc, suffix, nullptr, 0));
        pdf_dict_put(m_ctx, object, PDF_NAME(Resources), resources);
        pdf_dict_put(m_ctx, object, PDF_NAME(Contents), contents);
    }
    fz_always(m_ctx)
    {
        pdf_drop_obj(m_ctx, contents);
        pdf_drop_obj(m_ctx, resources);
        fz_drop_image(m_ctx, native);
        fz_drop_buffer(m_ctx, pngData);
        fz_drop_buffer(m_ctx, prefix);
        fz_drop_buffer(m_ctx, suffix);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        rollBackMutation(error);
        return false;
    }
    finishMutation();
    return true;
}

bool PdfEditSession::addPlacedAnnotation(int page, const QRectF& rect, const QByteArray& text,
                                         const QColor& color, float fontSize,
                                         const QByteArray& stampPng, QString* error)
{
    if (!m_canAnnotate) {
        *error = QCoreApplication::translate("PdfEditSession", "文档限制了批注，或含有签名字段。");
        return false;
    }
    if (!validatePlacement(page, rect, error))
        return false;
    const int rotation = pageRotation(page, error);
    if (!error->isEmpty() || !snapshot(error))
        return false;

    const bool stamp = !stampPng.isEmpty();
    const float rgb[] = {float(color.redF()), float(color.greenF()), float(color.blueF())};
    const qint64 timestamp = QDateTime::currentSecsSinceEpoch();
    pdf_page* pdfPage = nullptr;
    pdf_annot* annot = nullptr;
    fz_buffer* imageData = nullptr;
    fz_buffer* appearance = nullptr;
    fz_image* image = nullptr;
    pdf_obj* resources = nullptr;
    fz_var(pdfPage);
    fz_var(annot);
    fz_var(imageData);
    fz_var(appearance);
    fz_var(image);
    fz_var(resources);
    fz_try(m_ctx)
    {
        pdfPage = pdf_load_page(m_ctx, m_doc, page);
        annot = pdf_create_annot(m_ctx, pdfPage, stamp ? PDF_ANNOT_STAMP : PDF_ANNOT_FREE_TEXT);
        pdf_set_annot_rect(m_ctx, annot,
                           fz_make_rect(rect.left(), rect.top(), rect.right(), rect.bottom()));
        pdf_set_annot_flags(m_ctx, annot, PDF_ANNOT_IS_PRINT);
        pdf_set_annot_creation_date(m_ctx, annot, timestamp);
        pdf_set_annot_modification_date(m_ctx, annot, timestamp);
        if (stamp) {
            pdf_set_annot_contents(m_ctx, annot, "印章");
            imageData = fz_new_buffer_from_copied_data(m_ctx,
                reinterpret_cast<const unsigned char*>(stampPng.constData()), stampPng.size());
            image = fz_new_image_from_buffer(m_ctx, imageData);
            resources = pdf_new_dict(m_ctx, m_doc, 1);
            pdf_obj* images = pdf_dict_put_dict(m_ctx, resources, PDF_NAME(XObject), 1);
            pdf_dict_puts_drop(m_ctx, images, "I", pdf_add_image(m_ctx, m_doc, image));
            appearance = fz_new_buffer(m_ctx, 8);
            fz_append_string(m_ctx, appearance, "/I Do\n");
            // Counter the page rotation to keep the stamp upright in the view.
            pdf_set_annot_appearance(m_ctx, annot, "N", nullptr, fz_rotate(rotation),
                                     fz_unit_rect, resources, appearance);
        } else {
            fz_matrix transform;
            pdf_page_transform(m_ctx, pdfPage, nullptr, &transform);
            const float userUnit = std::hypot(transform.a, transform.b);
            pdf_set_annot_contents(m_ctx, annot, text.constData());
            pdf_set_annot_default_appearance(m_ctx, annot, "Helv", fontSize / userUnit, 3, rgb);
            if (color.alpha() < 255)
                pdf_set_annot_opacity(m_ctx, annot, static_cast<float>(color.alphaF()));
            pdf_update_annot(m_ctx, annot);
        }
    }
    fz_always(m_ctx)
    {
        pdf_drop_obj(m_ctx, resources);
        fz_drop_image(m_ctx, image);
        fz_drop_buffer(m_ctx, imageData);
        fz_drop_buffer(m_ctx, appearance);
        pdf_drop_annot(m_ctx, annot);
        pdf_drop_page(m_ctx, pdfPage);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        rollBackMutation(error);
        return false;
    }

    finishMutation();
    return true;
}

bool PdfEditSession::addDrawing(int pageNumber, Drawing type, const QPolygonF& points,
                                const QColor& color, QString* error, qreal width)
{
    error->clear();
    if (!m_canAnnotate) {
        *error = QCoreApplication::translate("PdfEditSession", "文档限制了批注，或含有签名字段。");
        return false;
    }
    const QSizeF size = pageSize(pageNumber, error);
    if (size.isEmpty())
        return false;
    const bool ink = type == Drawing::Ink;
    const QRectF box = points.boundingRect();
    if (!color.isValid() || !std::isfinite(width)
        || width < minDrawingWidth || width > maxDrawingWidth) {
        *error = QCoreApplication::translate("PdfEditSession", "请选择有效的颜色和 0.5 至 24 点的画笔粗细。");
        return false;
    }
    if (points.isEmpty() || points.size() > 20'000
        || (!ink && (box.width() < 2 || box.height() < 2))) {
        *error = QCoreApplication::translate("PdfEditSession", "请在页面上拖动，画出一个有效的标记。");
        return false;
    }
    QVector<fz_point> vertices;
    if (ink)
        vertices.reserve(points.size());
    const QRectF pageRect(QPointF(), size);
    for (const QPointF& point : points) {
        if (!std::isfinite(point.x()) || !std::isfinite(point.y()) || !pageRect.contains(point)) {
            *error = QCoreApplication::translate("PdfEditSession", "标记超出了页面。");
            return false;
        }
        if (ink)
            vertices.append(toFitz(point));
    }
    if (!snapshot(error))
        return false;

    const float rgb[] = {float(color.redF()), float(color.greenF()), float(color.blueF())};
    pdf_page* page = nullptr;
    pdf_annot* annot = nullptr;
    fz_var(page);
    fz_var(annot);
    fz_try(m_ctx)
    {
        page = pdf_load_page(m_ctx, m_doc, pageNumber);
        const auto subtype = ink ? PDF_ANNOT_INK
            : type == Drawing::Rectangle ? PDF_ANNOT_SQUARE : PDF_ANNOT_CIRCLE;
        annot = pdf_create_annot(m_ctx, page, subtype);
        float borderWidth = float(width);
        if (ink) {
            const int count = int(vertices.size());
            pdf_set_annot_ink_list(m_ctx, annot, 1, &count, vertices.constData());
            fz_matrix transform;
            pdf_page_transform(m_ctx, page, nullptr, &transform);
            borderWidth /= std::hypot(transform.a, transform.b);
        } else {
            pdf_set_annot_rect(m_ctx, annot,
                              fz_make_rect(box.left(), box.top(), box.right(), box.bottom()));
        }
        pdf_set_annot_border_width(m_ctx, annot, borderWidth);
        pdf_set_annot_color(m_ctx, annot, 3, rgb);
        const qint64 time = QDateTime::currentSecsSinceEpoch();
        pdf_set_annot_creation_date(m_ctx, annot, time);
        pdf_set_annot_modification_date(m_ctx, annot, time);
        pdf_update_annot(m_ctx, annot);
    }
    fz_always(m_ctx)
    {
        pdf_drop_annot(m_ctx, annot);
        pdf_drop_page(m_ctx, page);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        rollBackMutation(error);
        return false;
    }
    finishMutation();
    return true;
}

QList<PdfAnnotation> PdfEditSession::annotations(QString* error) const
{
    error->clear();
    QList<PdfAnnotation> items;
    if (!m_doc)
        return items;

    // Keep document-wide thread information, including references to locked comments.
    QSet<int> parents;
    pdf_page* page = nullptr;
    fz_var(page);
    fz_try(m_ctx)
    {
        const int total = pdf_count_pages(m_ctx, m_doc);
        for (int number = 0; number < total; ++number) {
            pdf_obj* object = pdf_lookup_page_obj(m_ctx, m_doc, number);
            auto* annots = pdf_dict_get(m_ctx, object, PDF_NAME(Annots));
            const int count = pdf_array_len(m_ctx, annots);
            if (count == 0)
                continue;
            for (int i = 0; i < count; ++i) {
                const int target = pdf_to_num(m_ctx,
                    pdf_dict_get(m_ctx, pdf_array_get(m_ctx, annots, i), PDF_NAME(IRT)));
                if (target > 0)
                    parents.insert(target);
            }
            page = pdf_load_page(m_ctx, m_doc, number);
            int index = 0;
            for (auto* annot = pdf_first_annot(m_ctx, page); annot;
                 annot = pdf_next_annot(m_ctx, annot), ++index) {
                if (!listedAnnotation(m_ctx, annot))
                    continue;
                pdf_obj* annotObject = pdf_annot_obj(m_ctx, annot);
                const int flags = pdf_annot_flags(m_ctx, annot);
                const fz_rect rect = pdf_bound_annot(m_ctx, annot);
                const auto type = pdf_annot_type(m_ctx, annot);
                const int objectNumber = pdf_to_num(m_ctx, annotObject);
                const int replyTo = replyParent(m_ctx, annotObject);
                const char* author = pdf_annot_author(m_ctx, annot);
                const char* contents = pdf_annot_contents(m_ctx, annot);
                const qint64 modified = pdf_annot_modification_date(m_ctx, annot);
                const qint64 created = modified > 0 ? modified
                    : pdf_annot_creation_date(m_ctx, annot);
                const QColor color = annotationColor(m_ctx, annot);
                const QRectF bounds = (flags & PDF_ANNOT_IS_NO_VIEW) ? QRectF()
                    : QRectF(rect.x0, rect.y0, rect.x1 - rect.x0, rect.y1 - rect.y0);
                items.append({{number, index}, objectNumber, replyTo,
                              QString::fromLatin1(pdf_string_from_annot_type(m_ctx, type)),
                              QString::fromUtf8(author), QString::fromUtf8(contents),
                              created > 0 ? QDateTime::fromSecsSinceEpoch(created) : QDateTime(),
                              bounds, color, m_canAnnotate && !(flags & lockedAnnotation),
                              m_canAnnotate && !(flags & undeletableAnnotation),
                              m_canAnnotate && !(flags & undeletableAnnotation) && color.isValid(),
                              m_canAnnotate && movableAnnotation(type, flags) && !bounds.isEmpty()});
            }
            pdf_drop_page(m_ctx, page);
            page = nullptr;
        }
    }
    fz_always(m_ctx)
    {
        pdf_drop_page(m_ctx, page);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        return {};
    }
    for (auto& item : items)
        item.deletable = item.deletable && !parents.contains(item.objectNumber);
    return items;
}

bool PdfEditSession::editAnnotation(PdfAnnotationRef ref, const QString& author,
                                   const QString& text, QString* error)
{
    return changeAnnotation(ref, AnnotationChange::Edit, author, text, {}, error);
}

bool PdfEditSession::colorAnnotation(PdfAnnotationRef ref, const QColor& color, QString* error)
{
    return changeAnnotation(ref, AnnotationChange::Color, {}, {}, color, error);
}

bool PdfEditSession::replyToAnnotation(PdfAnnotationRef ref, const QString& author,
                                      const QString& text, QString* error)
{
    return changeAnnotation(ref, AnnotationChange::Reply, author, text, {}, error);
}

bool PdfEditSession::deleteAnnotation(PdfAnnotationRef ref, QString* error)
{
    return changeAnnotation(ref, AnnotationChange::Delete, {}, {}, {}, error);
}

bool PdfEditSession::moveAnnotation(PdfAnnotationRef ref, QPointF delta, QString* error)
{
    return moveAnnotations({ref}, delta, error);
}

bool PdfEditSession::moveAnnotations(const QList<PdfAnnotationRef>& refs, QPointF delta,
                                     QString* error)
{
    error->clear();
    if (!m_canAnnotate || refs.isEmpty() || refs.first().page < 0
        || refs.first().page >= pageCount()) {
        *error = QCoreApplication::translate("PdfEditSession", "无法移动所选注解，或文档限制了注解操作。");
        return false;
    }
    if (!std::isfinite(delta.x()) || !std::isfinite(delta.y())) {
        *error = QCoreApplication::translate("PdfEditSession", "移动距离无效。");
        return false;
    }
    const int pageNumber = refs.first().page;
    QSet<int> indices;
    for (const auto& ref : refs) {
        if (ref.page != pageNumber || ref.index < 0) {
            *error = QCoreApplication::translate("PdfEditSession", "请选择同一页上的有效注解。");
            return false;
        }
        indices.insert(ref.index);
    }
    if (!snapshot(error))
        return false;

    QList<pdf_annot*> selected;
    selected.reserve(indices.size());
    pdf_page* page = nullptr;
    bool mutated = false;
    fz_var(page);
    fz_var(mutated);
    fz_try(m_ctx)
    {
        page = pdf_load_page(m_ctx, m_doc, pageNumber);
        fz_rect bounds = fz_empty_rect;
        int index = 0;
        for (auto* annot = pdf_first_annot(m_ctx, page); annot && selected.size() < indices.size();
             annot = pdf_next_annot(m_ctx, annot), ++index) {
            if (!indices.contains(index))
                continue;
            if (!listedAnnotation(m_ctx, annot)
                || !movableAnnotation(pdf_annot_type(m_ctx, annot), pdf_annot_flags(m_ctx, annot)))
                fz_throw(m_ctx, FZ_ERROR_ARGUMENT, QT_TRANSLATE_NOOP("PdfEditSession", "所选注解中有不可移动的项目。"));
            const fz_rect rect = pdf_bound_annot(m_ctx, annot);
            if (fz_is_empty_rect(rect) || !fz_is_valid_rect(rect) || fz_is_infinite_rect(rect))
                fz_throw(m_ctx, FZ_ERROR_ARGUMENT, QT_TRANSLATE_NOOP("PdfEditSession", "所选注解中有无效的区域。"));
            bounds = fz_union_rect(bounds, rect);
            selected.append(annot);
        }
        if (selected.size() != indices.size())
            fz_throw(m_ctx, FZ_ERROR_ARGUMENT, QT_TRANSLATE_NOOP("PdfEditSession", "所选注解已不存在。"));

        const fz_rect visible = pdf_bound_page(m_ctx, page, FZ_CROP_BOX);
        // Clamp the common offset against the group's bounds to keep its layout intact.
        const qreal dx = std::clamp(delta.x(), qMin(0.0, double(visible.x0 - bounds.x0)),
                                   qMax(0.0, double(visible.x1 - bounds.x1)));
        const qreal dy = std::clamp(delta.y(), qMin(0.0, double(visible.y0 - bounds.y0)),
                                   qMax(0.0, double(visible.y1 - bounds.y1)));
        if (dx != 0 || dy != 0) {
            fz_matrix transform;
            pdf_page_transform(m_ctx, page, nullptr, &transform);
            transform = fz_invert_matrix(transform);
            transform.e = transform.f = 0;
            const fz_point offset = fz_transform_point_xy(float(dx), float(dy), transform);
            const qint64 now = QDateTime::currentSecsSinceEpoch();
            mutated = true;
            for (auto* annot : std::as_const(selected))
                translateAnnotation(m_ctx, annot, offset, now);
        }
    }
    fz_always(m_ctx)
        pdf_drop_page(m_ctx, page);
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        if (mutated)
            rollBackMutation(error);
        else
            m_undo.removeLast();
        return false;
    }
    if (mutated)
        finishMutation();
    else
        m_undo.removeLast();
    return true;
}

bool PdfEditSession::changeAnnotation(PdfAnnotationRef ref, AnnotationChange change,
                                     const QString& author, const QString& text,
                                     const QColor& color, QString* error)
{
    error->clear();
    if (!m_canAnnotate || ref.page < 0 || ref.page >= pageCount() || ref.index < 0) {
        *error = QCoreApplication::translate("PdfEditSession", "无法修改该注解，或文档限制了注解操作。");
        return false;
    }
    if (author.contains(QChar::Null) || text.contains(QChar::Null)
        || (change == AnnotationChange::Reply && text.trimmed().isEmpty())
        || (change == AnnotationChange::Color && !color.isValid())) {
        *error = QCoreApplication::translate("PdfEditSession", "注解内容或颜色无效。");
        return false;
    }
    if (!snapshot(error))
        return false;

    const QByteArray note = text.toUtf8();
    const QByteArray name = author.toUtf8();
    const float rgb[3] = {color.isValid() ? float(color.redF()) : 0.0f,
                          color.isValid() ? float(color.greenF()) : 0.0f,
                          color.isValid() ? float(color.blueF()) : 0.0f};
    pdf_page* page = nullptr;
    pdf_annot* reply = nullptr;
    bool mutated = false;
    fz_var(page);
    fz_var(reply);
    fz_var(mutated);
    fz_try(m_ctx)
    {
        page = pdf_load_page(m_ctx, m_doc, ref.page);
        pdf_annot* annot = pdf_first_annot(m_ctx, page);
        for (int i = 0; annot && i < ref.index; ++i)
            annot = pdf_next_annot(m_ctx, annot);
        if (!annot || !listedAnnotation(m_ctx, annot))
            fz_throw(m_ctx, FZ_ERROR_ARGUMENT, QT_TRANSLATE_NOOP("PdfEditSession", "注解不存在。"));

        pdf_obj* object = pdf_annot_obj(m_ctx, annot);
        const auto type = pdf_annot_type(m_ctx, annot);
        const int flags = pdf_annot_flags(m_ctx, annot);
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        switch (change) {
        case AnnotationChange::Edit:
            if (flags & lockedAnnotation)
                fz_throw(m_ctx, FZ_ERROR_ARGUMENT, QT_TRANSLATE_NOOP("PdfEditSession", "该注解的内容已锁定。"));
            mutated = true;
            // Plain comment metadata must not regenerate a custom appearance, e.g. an image stamp.
            if (type == PDF_ANNOT_FREE_TEXT) {
                pdf_set_annot_contents(m_ctx, annot, note.constData());
                pdf_set_annot_author(m_ctx, annot, name.constData());
                pdf_set_annot_modification_date(m_ctx, annot, now);
                pdf_update_annot(m_ctx, annot);
            } else {
                pdf_dict_put_text_string(m_ctx, object, PDF_NAME(Contents), note.constData());
                pdf_dict_put_text_string(m_ctx, object, PDF_NAME(T), name.constData());
                pdf_dict_del(m_ctx, object, PDF_NAME(RC));
                pdf_dict_put_date(m_ctx, object, PDF_NAME(M), now);
            }
            break;
        case AnnotationChange::Color:
            if ((flags & undeletableAnnotation) || !recolorable(type))
                fz_throw(m_ctx, FZ_ERROR_ARGUMENT, QT_TRANSLATE_NOOP("PdfEditSession", "此注解的颜色不可修改。"));
            mutated = true;
            pdf_set_annot_color(m_ctx, annot, 3, rgb);
            pdf_set_annot_modification_date(m_ctx, annot, now);
            pdf_update_annot(m_ctx, annot);
            break;
        case AnnotationChange::Reply: {
            if (!pdf_is_indirect(m_ctx, object))
                fz_throw(m_ctx, FZ_ERROR_ARGUMENT, QT_TRANSLATE_NOOP("PdfEditSession", "该注解无法建立回复关系。"));
            mutated = true;
            reply = pdf_create_annot(m_ctx, page, PDF_ANNOT_TEXT);
            auto* replyObject = pdf_annot_obj(m_ctx, reply);
            pdf_dict_put(m_ctx, replyObject, PDF_NAME(IRT), object);
            pdf_dict_put(m_ctx, replyObject, PDF_NAME(RT), PDF_NAME(R));
            pdf_set_annot_flags(m_ctx, reply, PDF_ANNOT_IS_NO_VIEW);
            pdf_set_annot_contents(m_ctx, reply, note.constData());
            pdf_set_annot_author(m_ctx, reply, name.constData());
            pdf_set_annot_creation_date(m_ctx, reply, now);
            pdf_set_annot_modification_date(m_ctx, reply, now);
            pdf_update_annot(m_ctx, reply);
            break;
        }
        case AnnotationChange::Delete: {
            if (flags & undeletableAnnotation)
                fz_throw(m_ctx, FZ_ERROR_ARGUMENT, QT_TRANSLATE_NOOP("PdfEditSession", "该注解已锁定。"));
            const int target = pdf_to_num(m_ctx, object);
            if (target > 0) {
                const int pages = pdf_count_pages(m_ctx, m_doc);
                for (int p = 0; p < pages; ++p) {
                    auto* annots = pdf_dict_get(m_ctx, pdf_lookup_page_obj(m_ctx, m_doc, p),
                                                PDF_NAME(Annots));
                    const int count = pdf_array_len(m_ctx, annots);
                    for (int j = 0; j < count; ++j) {
                        auto* parent = pdf_dict_get(m_ctx, pdf_array_get(m_ctx, annots, j),
                                                    PDF_NAME(IRT));
                        if (pdf_to_num(m_ctx, parent) == target)
                            fz_throw(m_ctx, FZ_ERROR_ARGUMENT, QT_TRANSLATE_NOOP("PdfEditSession", "请先删除此注解的回复。"));
                    }
                }
            }
            mutated = true;
            pdf_delete_annot(m_ctx, page, annot);
            break;
        }
        }
    }
    fz_always(m_ctx)
    {
        pdf_drop_annot(m_ctx, reply);
        pdf_drop_page(m_ctx, page);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        if (mutated)
            rollBackMutation(error);
        else
            m_undo.removeLast();
        return false;
    }

    finishMutation();
    return true;
}

bool PdfEditSession::writeDocument(const QString& destination, pdf_document* doc,
                                   bool keepEncryption, QString* error)
{
    QSaveFile output(destination);
    if (!output.open(QIODevice::WriteOnly)) {
        *error = output.errorString();
        return false;
    }

    fz_output* pdfOutput = nullptr;
    fz_var(pdfOutput);
    fz_try(m_ctx)
    {
        pdf_write_options options = pdf_default_write_options;
        options.do_encrypt = keepEncryption ? PDF_ENCRYPT_KEEP : PDF_ENCRYPT_NONE;
        pdfOutput = fz_new_output(m_ctx, 64 * 1024, &output, writePdf, nullptr, nullptr);
        pdfOutput->tell = tellPdf;
        pdf_write_document(m_ctx, doc, pdfOutput, &options);
        fz_close_output(m_ctx, pdfOutput);
    }
    fz_always(m_ctx)
    {
        fz_drop_output(m_ctx, pdfOutput);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        return false;
    }
    if (!output.commit()) {
        *error = output.errorString();
        return false;
    }
    return true;
}

bool PdfEditSession::addNote(int pageNumber, QPointF position, const QString& author,
                             const QString& text, QString* error)
{
    error->clear();
    if (!m_canAnnotate || pageNumber < 0 || pageNumber >= pageCount()) {
        *error = QCoreApplication::translate("PdfEditSession", "当前页不可批注，或文档限制了批注。");
        return false;
    }
    if (!std::isfinite(position.x()) || !std::isfinite(position.y())
        || position.x() < 0 || position.x() > 1 || position.y() < 0 || position.y() > 1
        || text.trimmed().isEmpty() || text.contains(QChar::Null) || author.contains(QChar::Null)) {
        *error = QCoreApplication::translate("PdfEditSession", "请指定有效的批注位置与内容。");
        return false;
    }
    if (!snapshot(error))
        return false;

    const QByteArray utf8Text = text.toUtf8();
    const QByteArray utf8Author = author.toUtf8();
    const qint64 timestamp = QDateTime::currentSecsSinceEpoch();
    pdf_page* page = nullptr;
    pdf_annot* note = nullptr;
    fz_var(page);
    fz_var(note);
    fz_try(m_ctx)
    {
        page = pdf_load_page(m_ctx, m_doc, pageNumber);
        const fz_rect bounds = pdf_bound_page(m_ctx, page, FZ_CROP_BOX);
        const float width = bounds.x1 - bounds.x0;
        const float height = bounds.y1 - bounds.y0;
        if (!std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0)
            fz_throw(m_ctx, FZ_ERROR_FORMAT, "Invalid PDF page dimensions");
        const float size = std::min({24.0f, width, height});
        const float x = bounds.x0 + std::clamp(float(position.x()) * width - size / 2,
                                               0.0f, width - size);
        const float y = bounds.y0 + std::clamp(float(position.y()) * height - size / 2,
                                               0.0f, height - size);
        note = pdf_create_annot(m_ctx, page, PDF_ANNOT_TEXT);
        pdf_set_annot_rect(m_ctx, note, fz_make_rect(x, y, x + size, y + size));
        pdf_set_annot_contents(m_ctx, note, utf8Text.constData());
        pdf_set_annot_author(m_ctx, note, utf8Author.constData());
        pdf_set_annot_creation_date(m_ctx, note, timestamp);
        pdf_set_annot_modification_date(m_ctx, note, timestamp);
        pdf_update_annot(m_ctx, note);
    }
    fz_always(m_ctx)
    {
        pdf_drop_annot(m_ctx, note);
        pdf_drop_page(m_ctx, page);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        rollBackMutation(error);
        return false;
    }
    finishMutation();
    return true;
}

bool PdfEditSession::saveCopy(const QString& destination, QString* error)
{
    error->clear();
    if (!m_doc) {
        *error = QCoreApplication::translate("PdfEditSession", "没有打开的文档。");
        return false;
    }

    if (sameFilePath(m_path, destination)) {
        *error = QCoreApplication::translate("PdfEditSession", "编辑副本不能覆盖源 PDF。");
        return false;
    }
    const QByteArray bytes = documentBytes(error);
    if (bytes.isEmpty())
        return false;
    QSaveFile output(destination);
    if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size()
        || !output.commit()) {
        *error = output.errorString();
        return false;
    }
    return true;
}

QImage PdfEditSession::preview(int page, const QSize& bounds, QString* error) const
{
    error->clear();
    if (!m_ctx || !m_doc || bounds.isEmpty() || page < 0 || page >= pageCount()) {
        *error = QCoreApplication::translate("PdfEditSession", "页面或渲染尺寸无效。");
        return {};
    }

    pdf_page* pdfPage = nullptr;
    fz_pixmap* pixmap = nullptr;
    fz_var(pdfPage);
    fz_var(pixmap);
    fz_try(m_ctx)
    {
        pdfPage = pdf_load_page(m_ctx, m_doc, page);
        const fz_rect rect = pdf_bound_page(m_ctx, pdfPage, FZ_CROP_BOX);
        const double width = static_cast<double>(rect.x1) - rect.x0;
        const double height = static_cast<double>(rect.y1) - rect.y0;
        if (!std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0)
            fz_throw(m_ctx, FZ_ERROR_FORMAT, "Invalid PDF page dimensions");

        constexpr double maxPixels = 4'000'000;
        const double scale = std::min({bounds.width() / width, bounds.height() / height,
                                       144.0 / 72.0, std::sqrt(maxPixels / width / height)});
        const fz_matrix matrix = fz_scale(static_cast<float>(scale), static_cast<float>(scale));
        pixmap = pdf_new_pixmap_from_page_with_usage(m_ctx, pdfPage, matrix,
                                                     fz_device_rgb(m_ctx), 0, "View",
                                                     FZ_CROP_BOX);
    }
    fz_always(m_ctx)
    {
        pdf_drop_page(m_ctx, pdfPage);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        return {};
    }

    QImage copy;
    {
        const QImage image(fz_pixmap_samples(m_ctx, pixmap), fz_pixmap_width(m_ctx, pixmap),
                           fz_pixmap_height(m_ctx, pixmap), fz_pixmap_stride(m_ctx, pixmap),
                           QImage::Format_RGB888);
        copy = image.copy();
    }
    fz_drop_pixmap(m_ctx, pixmap);
    if (copy.isNull())
        *error = QCoreApplication::translate("PdfEditSession", "无法为页面分配图像。");
    return copy;
}

int PdfEditSession::pageRotation(int page, QString* error) const
{
    error->clear();
    if (!m_ctx || !m_doc || page < 0 || page >= pageCount()) {
        *error = QCoreApplication::translate("PdfEditSession", "页码超出范围。");
        return 0;
    }

    int rotation = 0;
    bool ok = true;
    fz_try(m_ctx)
    {
        pdf_obj* pageObject = pdf_lookup_page_obj(m_ctx, m_doc, page);
        rotation = pdf_dict_get_inheritable_int(m_ctx, pageObject, PDF_NAME(Rotate));
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        ok = false;
    }
    if (!ok)
        return 0;
    return ((rotation % 360) + 360) % 360;
}

int PdfEditSession::annotationCount(int page, QString* error) const
{
    error->clear();
    if (!m_ctx || !m_doc || page < 0 || page >= pageCount()) {
        *error = QCoreApplication::translate("PdfEditSession", "页码超出范围。");
        return 0;
    }

    pdf_page* pdfPage = nullptr;
    int count = 0;
    bool ok = true;
    fz_var(pdfPage);
    fz_try(m_ctx)
    {
        pdfPage = pdf_load_page(m_ctx, m_doc, page);
        // The page owns its annotation list, including the iterator results.
        for (pdf_annot* annot = pdf_first_annot(m_ctx, pdfPage); annot;
             annot = pdf_next_annot(m_ctx, annot)) {
            ++count;
        }
    }
    fz_always(m_ctx)
    {
        pdf_drop_page(m_ctx, pdfPage);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        ok = false;
    }
    return ok ? count : 0;
}

QSizeF PdfEditSession::pageSize(int page, QString* error) const
{
    error->clear();
    if (!m_ctx || !m_doc || page < 0 || page >= pageCount()) {
        *error = QCoreApplication::translate("PdfEditSession", "页码超出范围。");
        return {};
    }

    pdf_page* pdfPage = nullptr;
    fz_rect rect = fz_empty_rect;
    fz_var(pdfPage);
    fz_var(rect);
    fz_try(m_ctx)
    {
        pdfPage = pdf_load_page(m_ctx, m_doc, page);
        rect = pdf_bound_page(m_ctx, pdfPage, FZ_CROP_BOX);
    }
    fz_always(m_ctx)
    {
        pdf_drop_page(m_ctx, pdfPage);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfEditSession", fz_caught_message(m_ctx));
        return {};
    }
    return QSizeF(rect.x1 - rect.x0, rect.y1 - rect.y0);
}

} // namespace Reader
