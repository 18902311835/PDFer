#include "PdfAnnotationPanel.h"

#include <QComboBox>
#include <QHash>
#include <QCoreApplication>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QSaveFile>
#include <QSet>
#include <QSignalBlocker>
#include <QTextEdit>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace Reader {
namespace {

QString typeLabel(const QString& type)
{
    static const QHash<QString, QString> labels{
        {QStringLiteral("Text"), QCoreApplication::translate("Reader::PdfAnnotationPanel", "便笺")},
        {QStringLiteral("FreeText"), QCoreApplication::translate("Reader::PdfAnnotationPanel", "页上文字")},
        {QStringLiteral("Highlight"), QCoreApplication::translate("Reader::PdfAnnotationPanel", "高亮")},
        {QStringLiteral("Underline"), QCoreApplication::translate("Reader::PdfAnnotationPanel", "下划线")},
        {QStringLiteral("StrikeOut"), QCoreApplication::translate("Reader::PdfAnnotationPanel", "删除线")},
        {QStringLiteral("Squiggly"), QCoreApplication::translate("Reader::PdfAnnotationPanel", "波浪线")},
        {QStringLiteral("Stamp"), QCoreApplication::translate("Reader::PdfAnnotationPanel", "印章")},
        {QStringLiteral("Square"), QCoreApplication::translate("Reader::PdfAnnotationPanel", "矩形")},
        {QStringLiteral("Circle"), QCoreApplication::translate("Reader::PdfAnnotationPanel", "椭圆")},
        {QStringLiteral("Ink"), QCoreApplication::translate("Reader::PdfAnnotationPanel", "手绘")},
        {QStringLiteral("Line"), QCoreApplication::translate("Reader::PdfAnnotationPanel", "直线")},
        {QStringLiteral("Polygon"), QCoreApplication::translate("Reader::PdfAnnotationPanel", "多边形")},
        {QStringLiteral("PolyLine"), QCoreApplication::translate("Reader::PdfAnnotationPanel", "折线")},
        {QStringLiteral("Caret"), QCoreApplication::translate("Reader::PdfAnnotationPanel", "插入标记")},
        {QStringLiteral("FileAttachment"), QCoreApplication::translate("Reader::PdfAnnotationPanel", "附件注解")}
    };
    return labels.value(type, type);
}

} // namespace

PdfAnnotationPanel::PdfAnnotationPanel(QWidget* parent)
    : QDockWidget(tr("注解"), parent)
{
    setObjectName(QStringLiteral("ReaderAnnotations"));
    setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    auto* content = new QWidget(this);
    content->setMinimumWidth(245);
    auto* layout = new QVBoxLayout(content);
    m_search = new QLineEdit(content);
    m_search->setObjectName(QStringLiteral("AnnotationSearch"));
    m_search->setPlaceholderText(tr("搜索注解或作者"));
    m_search->setAccessibleName(tr("搜索注解或作者"));
    m_search->setClearButtonEnabled(true);
    layout->addWidget(m_search);

    auto* filters = new QHBoxLayout;
    m_type = new QComboBox(content);
    m_type->setObjectName(QStringLiteral("AnnotationFilter"));
    m_type->setAccessibleName(tr("筛选注解类型"));
    filters->addWidget(m_type, 1);
    m_count = new QLabel(content);
    filters->addWidget(m_count);
    layout->addLayout(filters);

    m_tree = new QTreeWidget(content);
    m_tree->setObjectName(QStringLiteral("AnnotationList"));
    m_tree->setAccessibleName(tr("按页分组的注解"));
    m_tree->setHeaderHidden(true);
    m_tree->setUniformRowHeights(true);
    m_tree->setAlternatingRowColors(true);
    layout->addWidget(m_tree, 3);

    m_detail = new QTextEdit(content);
    m_detail->setObjectName(QStringLiteral("AnnotationDetails"));
    m_detail->setAccessibleName(tr("注解正文"));
    m_detail->setReadOnly(true);
    layout->addWidget(m_detail, 2);

    m_edit = new QPushButton(tr("编辑…"), content);
    m_reply = new QPushButton(tr("回复…"), content);
    m_color = new QPushButton(tr("颜色…"), content);
    m_delete = new QPushButton(tr("删除"), content);
    auto* actions = new QHBoxLayout;
    for (auto* button : {m_edit, m_reply, m_color, m_delete}) {
        button->setMinimumWidth(0);
        actions->addWidget(button);
    }
    layout->addLayout(actions);
    m_export = new QPushButton(tr("导出全部注解…"), content);
    m_export->setObjectName(QStringLiteral("AnnotationExport"));
    m_export->setToolTip(tr("将当前文档的全部注解和回复导出为 JSON，包含尚未保存的注解"));
    layout->addWidget(m_export);
    setWidget(content);

    connect(m_search, &QLineEdit::textChanged, this, &PdfAnnotationPanel::rebuild);
    connect(m_type, &QComboBox::currentIndexChanged, this, &PdfAnnotationPanel::rebuild);
    connect(m_tree, &QTreeWidget::currentItemChanged, this, [this]() {
        updateSelection();
        emit annotationSelected();
    });
    connect(m_tree, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem*, int) {
        emit annotationSelected();
    });
    connect(m_edit, &QPushButton::clicked, this, &PdfAnnotationPanel::editRequested);
    connect(m_reply, &QPushButton::clicked, this, &PdfAnnotationPanel::replyRequested);
    connect(m_color, &QPushButton::clicked, this, &PdfAnnotationPanel::colorRequested);
    connect(m_delete, &QPushButton::clicked, this, &PdfAnnotationPanel::deleteRequested);
    connect(m_export, &QPushButton::clicked, this, &PdfAnnotationPanel::exportRequested);
    setAnnotations({}, false, false);
}

int PdfAnnotationPanel::itemIndex(const QTreeWidgetItem* item) const
{
    return item && item->data(0, Qt::UserRole).isValid()
        ? item->data(0, Qt::UserRole).toInt() : -1;
}

const PdfAnnotation* PdfAnnotationPanel::selectedAnnotation() const
{
    const int index = itemIndex(m_tree->currentItem());
    return index >= 0 && index < m_annotations.size() ? &m_annotations.at(index) : nullptr;
}

void PdfAnnotationPanel::setAnnotations(QList<PdfAnnotation> annotations, bool canReply,
                                        bool canCopy)
{
    const bool hadSelection = selectedAnnotation() != nullptr;
    const int object = hadSelection ? selectedAnnotation()->objectNumber : 0;
    const PdfAnnotationRef ref = hadSelection ? selectedAnnotation()->ref : PdfAnnotationRef();
    const QSignalBlocker treeBlocker(m_tree);
    m_tree->clear();
    m_annotations = std::move(annotations);
    m_canReply = canReply;
    m_canCopy = canCopy;
    m_error.clear();
    m_detail->setTextInteractionFlags(canCopy
        ? Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard : Qt::NoTextInteraction);
    {
        const QSignalBlocker blocker(m_type);
        const QString previous = m_type->currentData().toString();
        m_type->clear();
        m_type->addItem(tr("全部类型"), QString());
        QSet<QString> types;
        for (const auto& annotation : std::as_const(m_annotations))
            types.insert(annotation.type);
        QStringList sorted(types.begin(), types.end());
        sorted.sort();
        for (const auto& type : sorted)
            m_type->addItem(typeLabel(type), type);
        m_type->setCurrentIndex(qMax(0, m_type->findData(previous)));
    }
    rebuild();
    if (!hadSelection)
        return;
    const QSignalBlocker blocker(m_tree);
    for (QTreeWidgetItemIterator it(m_tree); *it; ++it) {
        const int index = itemIndex(*it);
        if (index < 0)
            continue;
        const auto& item = m_annotations.at(index);
        if (object > 0 ? item.objectNumber == object : item.ref == ref) {
            m_tree->setCurrentItem(*it);
            break;
        }
    }
    updateSelection();
}

void PdfAnnotationPanel::setError(const QString& message)
{
    setAnnotations({}, false, false);
    m_error = message;
    updateSelection();
}

bool PdfAnnotationPanel::exportSummary(const QString& destination, QString& error) const
{
    error.clear();
    if (!m_canCopy || m_annotations.isEmpty()) {
        error = tr("当前文档没有可导出的注解，或复制权限受限。");
        return false;
    }
    if (QFileInfo(destination).suffix().compare(QStringLiteral("json"), Qt::CaseInsensitive) != 0) {
        error = tr("请使用 .json 文件名保存注解摘要。");
        return false;
    }

    QJsonArray annotations;
    for (const auto& item : m_annotations) {
        const QJsonValue modified = item.modified.isValid()
            ? QJsonValue(item.modified.toUTC().toString(Qt::ISODateWithMs)) : QJsonValue();
        annotations.append(QJsonObject{
            {QStringLiteral("page"), item.ref.page + 1},
            {QStringLiteral("indexOnPage"), item.ref.index},
            {QStringLiteral("objectNumber"), item.objectNumber},
            {QStringLiteral("replyToObjectNumber"), item.replyTo},
            {QStringLiteral("type"), item.type},
            {QStringLiteral("author"), item.author},
            {QStringLiteral("content"), item.contents},
            {QStringLiteral("modifiedUtc"), modified},
            {QStringLiteral("color"), item.color.isValid() ? item.color.name(QColor::HexRgb) : QString()}
        });
    }
    const QJsonObject summary{{QStringLiteral("format"), QStringLiteral("pdfer.annotation-summary")},
                              {QStringLiteral("version"), 1},
                              {QStringLiteral("annotations"), annotations}};
    const QByteArray data = QJsonDocument(summary).toJson(QJsonDocument::Indented);
    QSaveFile file(destination);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        error = file.errorString();
        return false;
    }
    return true;
}

void PdfAnnotationPanel::rebuild()
{
    const int previous = itemIndex(m_tree->currentItem());
    const QSignalBlocker blocker(m_tree);
    m_tree->clear();

    const QString filterType = m_type->currentData().toString();
    const QString query = m_search->text().simplified();
    QHash<int, int> byObject;
    for (int i = 0; i < m_annotations.size(); ++i) {
        if (m_annotations.at(i).objectNumber > 0)
            byObject.insert(m_annotations.at(i).objectNumber, i);
    }
    QSet<int> included;
    int matchingCount = 0;
    for (int i = 0; i < m_annotations.size(); ++i) {
        const auto& item = m_annotations.at(i);
        if (!filterType.isEmpty() && filterType != item.type)
            continue;
        if (!query.isEmpty() && !item.contents.simplified().contains(query, Qt::CaseInsensitive)
            && !item.author.simplified().contains(query, Qt::CaseInsensitive)
            && !typeLabel(item.type).contains(query, Qt::CaseInsensitive))
            continue;
        ++matchingCount;
        for (int parent = i; parent >= 0 && !included.contains(parent);
             parent = byObject.value(m_annotations.at(parent).replyTo, -1)) {
            included.insert(parent);
        }
    }
    m_count->setText(tr("%1 / %2 条").arg(matchingCount).arg(m_annotations.size()));

    QHash<int, QTreeWidgetItem*> pages;
    QHash<int, QTreeWidgetItem*> rows;
    for (int i = 0; i < m_annotations.size(); ++i) {
        if (!included.contains(i))
            continue;
        const auto& item = m_annotations.at(i);
        auto* group = pages.value(item.ref.page);
        if (!group) {
            group = new QTreeWidgetItem(m_tree, {tr("第 %1 页").arg(item.ref.page + 1)});
            group->setFlags(Qt::ItemIsEnabled);
            auto font = group->font(0);
            font.setBold(true);
            group->setFont(0, font);
            pages.insert(item.ref.page, group);
        }
        const QString kind = item.replyTo > 0 ? tr("回复 · %1").arg(typeLabel(item.type))
                                             : typeLabel(item.type);
        const QString author = item.author.simplified();
        const QString summary = item.contents.simplified();
        auto* row = new QTreeWidgetItem(group, {summary.isEmpty()
            ? tr("%1 · %2").arg(kind, author.isEmpty() ? tr("未署名") : author)
            : tr("%1 · %2").arg(kind, summary.left(140))});
        row->setData(0, Qt::UserRole, i);
        rows.insert(i, row);
    }

    // Imported PDFs can have dangling or cyclic reply links. Keep those rows navigable.
    for (int i = 0; i < m_annotations.size(); ++i) {
        auto* row = rows.value(i);
        const int target = byObject.value(m_annotations.at(i).replyTo, -1);
        auto* parent = rows.value(target);
        if (!row || !parent || m_annotations.at(target).ref.page != m_annotations.at(i).ref.page)
            continue;
        auto* ancestor = parent;
        while (ancestor && ancestor != row)
            ancestor = ancestor->parent();
        if (!ancestor) {
            row->parent()->removeChild(row);
            parent->addChild(row);
        }
    }
    m_tree->expandAll();
    if (auto* row = rows.value(previous))
        m_tree->setCurrentItem(row);
    updateSelection();
    if (previous >= 0 && !m_tree->currentItem())
        emit annotationSelected();
}

void PdfAnnotationPanel::updateSelection()
{
    const auto* item = selectedAnnotation();
    m_edit->setEnabled(item && item->editable);
    m_reply->setEnabled(item && m_canReply && item->objectNumber > 0);
    m_color->setEnabled(item && item->colorEditable);
    m_delete->setEnabled(item && item->deletable);
    m_export->setEnabled(m_canCopy && !m_annotations.isEmpty());
    m_delete->setToolTip(item && !item->deletable ? tr("删除受锁定、权限或回复关系限制。")
                                                : QString());
    if (!item) {
        const QString empty = m_annotations.isEmpty() ? tr("此文档还没有注解。")
                                                       : tr("选择一条注解查看详情。");
        m_detail->setPlainText(m_error.isEmpty() ? empty : m_error);
        return;
    }
    const QString author = item->author.isEmpty() ? tr("未署名") : item->author;
    QString details = tr("第 %1 页 · %2 · %3")
        .arg(item->ref.page + 1).arg(typeLabel(item->type), author);
    if (item->modified.isValid())
        details += u'\n' + QLocale().toString(item->modified, QLocale::ShortFormat);
    if (!item->contents.isEmpty())
        details += QStringLiteral("\n\n") + item->contents;
    m_detail->setPlainText(details);
}

QRectF PdfAnnotationPanel::selectedBounds() const
{
    const auto* item = selectedAnnotation();
    if (!item)
        return {};
    const auto* row = m_tree->currentItem();
    for (const auto* candidate = row; candidate; candidate = candidate->parent()) {
        const int index = itemIndex(candidate);
        if (index < 0)
            break;
        const QRectF bounds = m_annotations.at(index).bounds;
        if (!bounds.isEmpty())
            return bounds;
    }
    return {};
}

const PdfAnnotation* PdfAnnotationPanel::annotation(PdfAnnotationRef ref) const
{
    const auto it = std::find_if(m_annotations.cbegin(), m_annotations.cend(),
                                 [ref](const PdfAnnotation& item) { return item.ref == ref; });
    return it == m_annotations.cend() ? nullptr : &*it;
}

const PdfAnnotation* PdfAnnotationPanel::selectMovableAt(int page, QPointF position, QSizeF margin)
{
    int best = -1;
    qreal bestArea = 0;
    bool insideBest = false;
    for (int index = 0; index < m_annotations.size(); ++index) {
        const auto& item = m_annotations.at(index);
        if (item.ref.page != page || !item.movable
            || !item.bounds.adjusted(-margin.width(), -margin.height(),
                                     margin.width(), margin.height()).contains(position))
            continue;
        const bool inside = item.bounds.contains(position);
        const qreal area = item.bounds.width() * item.bounds.height();
        if (best < 0 || (inside && !insideBest) || (inside == insideBest && area <= bestArea)) {
            best = index;
            bestArea = area;
            insideBest = inside;
        }
    }
    selectAnnotationAtIndex(best);
    return best >= 0 ? &m_annotations.at(best) : nullptr;
}

QList<PdfAnnotationRef> PdfAnnotationPanel::selectMovableIn(int page, const QRectF& area,
                                                          const QRectF& pageBounds)
{
    QList<PdfAnnotationRef> selected;
    int lastIndex = -1;
    // Search the annotations on the page independently of sidebar filters.
    for (int index = 0; index < m_annotations.size(); ++index) {
        const auto& item = m_annotations.at(index);
        if (item.ref.page != page || !item.movable)
            continue;
        const QRectF visible = item.bounds.intersected(pageBounds);
        if (!visible.isEmpty() && area.contains(visible)) {
            selected.append(item.ref);
            lastIndex = index;
        }
    }
    selectAnnotationAtIndex(selected.size() == 1 ? lastIndex : -1);
    return selected;
}

void PdfAnnotationPanel::selectAnnotationAtIndex(int index)
{
    const QSignalBlocker blocker(m_tree);
    QTreeWidgetItem* row = nullptr;
    if (index >= 0) {
        for (QTreeWidgetItemIterator it(m_tree); *it; ++it) {
            if (itemIndex(*it) == index) {
                row = *it;
                break;
            }
        }
    }
    m_tree->setCurrentItem(row);
    if (row)
        m_tree->scrollToItem(row);
    updateSelection();
}

bool PdfAnnotationPanel::selectAt(int page, QPointF position)
{
    QTreeWidgetItem* best = nullptr;
    qreal bestArea = 0;
    for (QTreeWidgetItemIterator it(m_tree); *it; ++it) {
        const int index = itemIndex(*it);
        if (index < 0)
            continue;
        const auto& item = m_annotations.at(index);
        if (item.ref.page != page || item.bounds.isEmpty() || !item.bounds.contains(position))
            continue;
        const qreal area = item.bounds.width() * item.bounds.height();
        if (!best || area < bestArea) {
            best = *it;
            bestArea = area;
        }
    }
    if (best) {
        const QSignalBlocker blocker(m_tree);
        m_tree->setCurrentItem(best);
        m_tree->scrollToItem(best);
        updateSelection();
    }
    return best != nullptr;
}

} // namespace Reader
