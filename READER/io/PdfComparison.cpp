#include "PdfComparison.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QPainter>
#include <QPdfDocumentRenderOptions>
#include <algorithm>
#include <cmath>
#include <utility>

namespace Reader {
namespace {

QSizeF pageSize(QPdfDocument& document, int page)
{
    const auto size = document.pagePointSize(page);
    if (!size.isValid() || size.isEmpty() ||
        !std::isfinite(size.width()) || !std::isfinite(size.height()))
        return {};
    return size;
}

QImage renderPage(QPdfDocument& document, int page)
{
    const QSizeF points = pageSize(document, page);
    if (points.isEmpty())
        return {};
    const qreal scale = qMin(PdfComparison::ReferenceDpi / 72.0,
                             PdfComparison::MaxImageEdge / qMax(points.width(), points.height()));
    const QSize size = (points * scale).toSize().expandedTo(QSize(1, 1));
    QPdfDocumentRenderOptions options;
    options.setRenderFlags(QPdfDocumentRenderOptions::RenderFlag::Annotations);
    QImage rendered = document.render(page, size, options);
    if (rendered.isNull() || rendered.format() == QImage::Format_RGB32)
        return rendered;

    QImage opaque(rendered.size(), QImage::Format_RGB32);
    if (!opaque.isNull()) {
        opaque.fill(Qt::white);
        QPainter painter(&opaque);
        painter.drawImage(0, 0, rendered);
    }
    return opaque;
}

bool snapshot(const PdfComparisonInput& input, const QString& destination, QByteArray& digest,
              const std::function<bool()>& cancelled, QString& error)
{
    if (!digest.isEmpty())
        return true;
    QFile output(destination);
    if (!output.open(QIODevice::WriteOnly)) {
        error = output.errorString();
        return false;
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const auto append = [&](QByteArrayView data) {
        if (output.write(data.data(), data.size()) != data.size()) {
            error = output.errorString();
            return false;
        }
        hash.addData(data);
        return true;
    };
    if (!input.preview.isEmpty()) {
        if (!append(input.preview))
            return false;
    } else {
        QFileInfo info(input.path);
        QFile source(input.path);
        if (!info.isFile() || !source.open(QIODevice::ReadOnly)) {
            error = QCoreApplication::translate("PdfComparison", "无法打开要比较的 PDF。");
            return false;
        }
        const auto modified = info.lastModified();
        const auto size = info.size();
        if (input.expectedSize >= 0 && (size != input.expectedSize || modified != input.expectedModified)) {
            error = QCoreApplication::translate("PdfComparison", "源文件已发生变化，请重新打开后比较。");
            return false;
        }
        QByteArray buffer(1024 * 1024, Qt::Uninitialized);
        while (!cancelled()) {
            const auto bytes = source.read(buffer.data(), buffer.size());
            if (bytes < 0) {
                error = source.errorString();
                return false;
            }
            if (bytes == 0)
                break;
            if (!append(QByteArrayView(buffer.constData(), bytes)))
                return false;
        }
        if (cancelled())
            return false;
        info.refresh();
        if (size != output.pos() || size != info.size() || modified != info.lastModified()) {
            error = QCoreApplication::translate("PdfComparison", "文件在比较期间发生变化，请重新开始。");
            return false;
        }
    }
    if (!output.flush()) {
        error = output.errorString();
        return false;
    }
    digest = hash.result().toHex();
    return true;
}

struct PageFingerprint
{
    QSizeF points;
    QByteArray signature;
};

using Fingerprints = QList<PageFingerprint>;

bool sameSize(QSizeF a, QSizeF b)
{
    return std::abs(a.width() - b.width()) < 0.01 && std::abs(a.height() - b.height()) < 0.01;
}

bool samePage(const PageFingerprint& a, const PageFingerprint& b)
{
    return a.signature == b.signature && sameSize(a.points, b.points);
}

using Anchor = QPair<int, int>;

QList<Anchor> uniqueAnchors(const Fingerprints& before, const Fingerprints& after)
{
    QHash<QByteArray, int> beforeCounts;
    QHash<QByteArray, int> afterPositions;
    for (const auto& page : before)
        ++beforeCounts[page.signature];
    for (int i = 0; i < after.size(); ++i) {
        auto position = afterPositions.find(after.at(i).signature);
        if (position == afterPositions.end())
            afterPositions.insert(after.at(i).signature, i);
        else
            position.value() = -1;
    }

    // Select the longest in-order run of unique identical pages.
    QList<Anchor> candidates;
    QList<int> predecessor;
    QList<int> tails;
    for (int i = 0; i < before.size(); ++i) {
        const auto& page = before.at(i);
        const int j = afterPositions.value(page.signature, -1);
        if (j < 0 || beforeCounts.value(page.signature) != 1 || !samePage(page, after.at(j)))
            continue;
        auto tail = std::lower_bound(tails.begin(), tails.end(), j, [&](int index, int target) {
            return candidates.at(index).second < target;
        });
        const int candidate = static_cast<int>(candidates.size());
        predecessor.append(tail == tails.begin() ? -1 : *std::prev(tail));
        candidates.append({i, j});
        if (tail == tails.end())
            tails.append(candidate);
        else
            *tail = candidate;
    }

    QList<Anchor> anchors;
    if (!tails.isEmpty()) {
        for (int i = tails.last(); i >= 0; i = predecessor.at(i))
            anchors.append(candidates.at(i));
        std::reverse(anchors.begin(), anchors.end());
    }
    return anchors;
}

QList<PdfPageDifference> alignPages(const Fingerprints& before, const Fingerprints& after)
{
    QList<PdfPageDifference> output;
    output.reserve(qMax(before.size(), after.size()));
    const auto append = [&](int i, int j) {
        const auto beforeSize = i < 0 ? QSizeF() : before.at(i).points;
        const auto afterSize = j < 0 ? QSizeF() : after.at(j).points;
        PdfPageChange status = PdfPageChange::Unchanged;
        if (i < 0)
            status = PdfPageChange::Added;
        else if (j < 0)
            status = PdfPageChange::Removed;
        else if (!sameSize(beforeSize, afterSize))
            status = PdfPageChange::Resized;
        else if (before.at(i).signature != after.at(j).signature)
            status = PdfPageChange::Modified;
        output.append({i, j, status, beforeSize, afterSize});
    };

    int i = 0;
    int j = 0;
    auto anchors = uniqueAnchors(before, after);
    anchors.append({static_cast<int>(before.size()), static_cast<int>(after.size())});
    for (const auto& [beforeAnchor, afterAnchor] : anchors) {
        int iEnd = beforeAnchor;
        int jEnd = afterAnchor;
        // Repeated pages can be matched next to a stable anchor.
        while (i < iEnd && j < jEnd && samePage(before.at(iEnd - 1), after.at(jEnd - 1))) {
            --iEnd;
            --jEnd;
        }
        while (i < iEnd || j < jEnd)
            append(i < iEnd ? i++ : -1, j < jEnd ? j++ : -1);
        while (i < beforeAnchor)
            append(i++, j++);
        if (i < before.size())
            append(i++, j++);
    }
    return output;
}

} // namespace

PdfComparison::PdfComparison(PdfComparisonInput before, PdfComparisonInput after, QString beforePassword)
    : m_before(std::move(before)), m_after(std::move(after)), m_beforePassword(std::move(beforePassword)),
      m_snapshots(QDir::temp().filePath(QStringLiteral("pdfer-compare-XXXXXX")))
{
}

PdfComparisonResult PdfComparison::compare(const QString& afterPassword,
                                           const std::function<bool()>& cancelled,
                                           const std::function<void(int, int)>& progress)
{
    PdfComparisonResult result;
    if (!m_snapshots.isValid()) {
        result.error = QCoreApplication::translate("PdfComparison", "无法创建比较所需的临时目录。");
        return result;
    }
    const QString beforePath = m_snapshots.filePath(QStringLiteral("before.pdf"));
    const QString afterPath = m_snapshots.filePath(QStringLiteral("after.pdf"));
    if (!snapshot(m_before, beforePath, m_beforeHash, cancelled, result.error) ||
        !snapshot(m_after, afterPath, m_afterHash, cancelled, result.error) || cancelled()) {
        if (cancelled())
            result.status = PdfComparisonResult::Status::Cancelled;
        return result;
    }

    if (m_beforeDocument.status() != QPdfDocument::Status::Ready) {
        m_beforeDocument.setPassword(m_beforePassword);
        if (m_beforeDocument.load(beforePath) != QPdfDocument::Error::None) {
            result.error = QCoreApplication::translate("PdfComparison", "无法读取基准 PDF：%1").arg(m_before.name);
            return result;
        }
    }

    m_afterDocument.setPassword(afterPassword);
    const auto error = m_afterDocument.load(afterPath);
    if (error == QPdfDocument::Error::IncorrectPassword) {
        result.status = PdfComparisonResult::Status::PasswordRequired;
        return result;
    }
    if (error != QPdfDocument::Error::None) {
        result.error = QCoreApplication::translate("PdfComparison", "无法读取新版 PDF：%1").arg(m_after.name);
        return result;
    }

    result.beforeCount = m_beforeDocument.pageCount();
    result.afterCount = m_afterDocument.pageCount();
    if (result.beforeCount <= 0 || result.afterCount <= 0) {
        result.error = QCoreApplication::translate("PdfComparison", "其中一份 PDF 没有可比较的页面。");
        return result;
    }

    int done = 0;
    const int total = result.beforeCount + result.afterCount;
    progress(0, total);
    const auto scan = [&](QPdfDocument& document, Fingerprints& pages, const QString& name) {
        pages.reserve(document.pageCount());
        for (int i = 0; i < document.pageCount(); ++i) {
            if (cancelled()) {
                result.status = PdfComparisonResult::Status::Cancelled;
                return false;
            }
            const QImage image = renderPage(document, i);
            if (image.isNull()) {
                result.error = QCoreApplication::translate("PdfComparison", "无法渲染 %1 的第 %2 页。").arg(name).arg(i + 1);
                return false;
            }
            QCryptographicHash hash(QCryptographicHash::Sha256);
            hash.addData(QByteArray::number(image.width()));
            hash.addData(QByteArrayView("x", 1));
            hash.addData(QByteArray::number(image.height()));
            hash.addData(QByteArrayView(":", 1));
            hash.addData(QByteArrayView(reinterpret_cast<const char*>(image.constBits()), image.sizeInBytes()));
            pages.append({pageSize(document, i), hash.result()});
            ++done;
            if (done == total || done % 8 == 0)
                progress(done, total);
        }
        return true;
    };

    Fingerprints before;
    Fingerprints after;
    if (!scan(m_beforeDocument, before, m_before.name) || !scan(m_afterDocument, after, m_after.name))
        return result;
    if (cancelled()) {
        result.status = PdfComparisonResult::Status::Cancelled;
        return result;
    }

    result.status = PdfComparisonResult::Status::Complete;
    result.beforeHash = m_beforeHash;
    result.afterHash = m_afterHash;
    result.pages = alignPages(before, after);
    return result;
}

PdfComparisonPreview PdfComparison::preview(const PdfPageDifference& page)
{
    PdfComparisonPreview result;
    if (page.before >= 0)
        result.before = renderPage(m_beforeDocument, page.before);
    if (page.after >= 0)
        result.after = renderPage(m_afterDocument, page.after);
    if (page.change != PdfPageChange::Modified || result.before.isNull() ||
        result.before.size() != result.after.size())
        return result;

    constexpr int tile = 24;
    const int width = result.before.width();
    const int height = result.before.height();
    for (int y = 0; y < height; y += tile) {
        const int bottom = qMin(y + tile, height);
        for (int x = 0; x < width; x += tile) {
            const int right = qMin(x + tile, width);
            qint64 changed = 0;
            for (int row = y; row < bottom; ++row) {
                const auto* before = reinterpret_cast<const QRgb*>(result.before.constScanLine(row));
                const auto* after = reinterpret_cast<const QRgb*>(result.after.constScanLine(row));
                for (int column = x; column < right; ++column)
                    changed += before[column] != after[column];
            }
            if (changed > 0) {
                result.changedPixels += changed;
                result.highlights.append(QRect(x, y, right - x, bottom - y));
            }
        }
    }
    return result;
}

} // namespace Reader
