#include "PageManagerDialog.h"

#include "PdfEditSession.h"

#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <optional>
#include <utility>

namespace Reader {

namespace {

constexpr double pointsPerMillimeter = 72.0 / 25.4;
constexpr QSize pageCell(140, 181);
constexpr QSize thumbnailSize(106, 136);

QString editorStyle(const QPalette& palette)
{
    QColor accent = palette.highlight().color();
    if (accent.lightness() > 112)
        accent = accent.darker(135);
    return QStringLiteral(R"(
        QDialog#PageOrganizer, QDialog#PageCrop { background: palette(base); }
        QWidget#PageSidebar { background: palette(alternate-base); border-radius: 9px; }
        QListWidget#EditablePageGrid {
            background: palette(alternate-base);
            border: 1px solid palette(mid);
            border-radius: 8px;
        }
        QPushButton, QLineEdit, QComboBox, QDoubleSpinBox {
            color: palette(text);
            background: palette(base);
            border: 1px solid palette(mid);
            border-radius: 5px;
            padding: 4px 9px;
            min-height: 20px;
        }
        QPushButton:hover { background: palette(alternate-base); }
        QPushButton:focus, QLineEdit:focus, QComboBox:focus, QDoubleSpinBox:focus {
            border-color: palette(highlight);
        }
        QPushButton:disabled { color: palette(mid); }
        QPushButton#PageEditorApply {
            background: %1;
            border-color: %1;
            color: white;
            padding: 5px 13px;
        }
        QPushButton#PageEditorApply:hover { background: %2; }
        QPushButton#PageEditorApply:disabled {
            background: palette(alternate-base);
            border-color: palette(mid);
            color: palette(mid);
        }
    )").arg(accent.name(), accent.darker(115).name());
}

class PageGrid : public QListWidget
{
public:
    PageGrid(QWidget* parent, bool canMove, std::function<void(int)> move)
        : QListWidget(parent), m_move(std::move(move)), m_canMove(canMove)
    {
        m_autoScroll.setInterval(28);
        connect(&m_autoScroll, &QTimer::timeout, this, [this]() {
            const int step = m_pointer.y() < 22 ? -22
                            : m_pointer.y() >= viewport()->height() - 22 ? 22 : 0;
            if (step != 0) {
                QScrollBar* bar = verticalScrollBar();
                bar->setValue(bar->value() + step);
                setBoundary(boundaryAt(m_pointer));
            }
        });
    }

protected:
    void mousePressEvent(QMouseEvent* event) override
    {
        if (m_canMove && event->button() == Qt::LeftButton) {
            m_origin = event->position().toPoint();
            m_pressed = indexAt(m_origin);
            m_deferSelection = m_pressed.isValid() && selectionModel()->isSelected(m_pressed)
                && selectedItems().size() > 1 && event->modifiers() == Qt::NoModifier;
            if (m_deferSelection) {
                event->accept();
                return;
            }
        }
        QListWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (m_pressed.isValid() && event->buttons().testFlag(Qt::LeftButton)
            && (event->position().toPoint() - m_origin).manhattanLength()
                   >= QApplication::startDragDistance()) {
            if (!m_dragging) {
                m_dragging = true;
                viewport()->setCursor(Qt::ClosedHandCursor);
                m_autoScroll.start();
            }
        }
        if (m_dragging) {
            m_pointer = event->position().toPoint();
            setBoundary(boundaryAt(m_pointer));
            event->accept();
            return;
        }
        QListWidget::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() != Qt::LeftButton) {
            QListWidget::mouseReleaseEvent(event);
            return;
        }
        const bool dragging = m_dragging;
        const bool deferred = m_deferSelection;
        const int before = boundaryAt(event->position().toPoint());
        const int clicked = m_pressed.row();
        resetDrag();
        if (dragging) {
            if (before >= 0)
                m_move(before);
            event->accept();
        } else if (deferred) {
            setCurrentRow(clicked, QItemSelectionModel::ClearAndSelect);
            event->accept();
        } else {
            QListWidget::mouseReleaseEvent(event);
        }
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        if (m_dragging && event->key() == Qt::Key_Escape) {
            resetDrag();
            event->accept();
            return;
        }
        QListWidget::keyPressEvent(event);
    }

    void paintEvent(QPaintEvent* event) override
    {
        QListWidget::paintEvent(event);
        if (m_before < 0 || count() == 0)
            return;
        const bool append = m_before == count();
        const QRect itemRect = visualItemRect(item(append ? count() - 1 : m_before));
        if (itemRect.isEmpty())
            return;
        const int x = append ? itemRect.right() + 1 : itemRect.left() + 1;
        QPainter painter(viewport());
        painter.setPen(QPen(palette().highlight().color(), 3, Qt::SolidLine, Qt::RoundCap));
        painter.drawLine(x, itemRect.top() + 10, x, itemRect.bottom() - 10);
    }

private:
    int boundaryAt(const QPoint& point) const
    {
        if (!viewport()->rect().contains(point))
            return -1;
        if (const auto* hit = itemAt(point)) {
            const QRect rect = visualItemRect(hit);
            return row(hit) + (point.x() > rect.center().x() ? 1 : 0);
        }
        // Empty space on the right still belongs to the row currently under the pointer.
        const int width = gridSize().width();
        if (width > 0) {
            for (int x = width / 2; x < viewport()->width(); x += width) {
                if (const auto* hit = itemAt(QPoint(x, point.y()))) {
                    if (point.x() < x)
                        return row(hit);
                } else if (x > width / 2) {
                    if (const auto* previous = itemAt(QPoint(x - width, point.y())))
                        return row(previous) + 1;
                }
            }
        }
        return count();
    }

    void setBoundary(int before)
    {
        if (m_before != before) {
            m_before = before;
            viewport()->update();
        }
    }

    void resetDrag()
    {
        m_autoScroll.stop();
        m_pressed = QPersistentModelIndex();
        m_dragging = false;
        m_deferSelection = false;
        viewport()->unsetCursor();
        setBoundary(-1);
    }

    std::function<void(int)> m_move;
    bool m_canMove;
    QTimer m_autoScroll;
    QPersistentModelIndex m_pressed;
    QPoint m_origin;
    QPoint m_pointer;
    int m_before = -1;
    bool m_deferSelection = false;
    bool m_dragging = false;
};

class PageThumbnailDelegate : public QStyledItemDelegate
{
public:
    PageThumbnailDelegate(QObject* parent, std::function<QIcon(int)> thumbnail)
        : QStyledItemDelegate(parent), m_thumbnail(std::move(thumbnail)) {}

    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override
    {
        return pageCell;
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override
    {
        const bool selected = option.state.testFlag(QStyle::State_Selected);
        const bool focused = option.state.testFlag(QStyle::State_HasFocus);
        const QRect card = option.rect.adjusted(6, 6, -6, -6);
        const auto& palette = option.palette;
        const QColor accent = palette.highlight().color();
        QColor tint = accent;
        tint.setAlpha(29);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(selected || focused ? accent : palette.mid().color(),
                             selected || focused ? 1.5 : 0.7));
        painter->setBrush(palette.base());
        painter->drawRoundedRect(card, 8, 8);
        if (selected) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(tint);
            painter->drawRoundedRect(card.adjusted(1, 1, -1, -1), 7, 7);
        }

        const QRect frame(card.center().x() - thumbnailSize.width() / 2,
                          card.top() + 10, thumbnailSize.width(), thumbnailSize.height());
        const QPixmap page = m_thumbnail(index.row()).pixmap(thumbnailSize);
        if (page.isNull()) {
            const QRect placeholder(frame.center().x() - 35, frame.top() + 16, 70, 100);
            painter->setPen(Qt::NoPen);
            painter->setBrush(palette.alternateBase());
            painter->drawRoundedRect(placeholder, 3, 3);
        } else {
            const QSize size = page.deviceIndependentSize().toSize();
            const QRect image(QPoint(frame.center().x() - size.width() / 2,
                                     frame.center().y() - size.height() / 2), size);
            QColor shadow = palette.shadow().color();
            shadow.setAlpha(38);
            painter->fillRect(image.translated(1, 2), shadow);
            painter->drawPixmap(image, page);
        }
        painter->setFont(option.font);
        painter->setPen(palette.text().color());
        painter->drawText(card.adjusted(4, -1, -4, -4),
                          Qt::AlignBottom | Qt::AlignHCenter, index.data().toString());
        painter->restore();
    }

private:
    std::function<QIcon(int)> m_thumbnail;
};

class CropPreview : public QWidget
{
public:
    explicit CropPreview(QWidget* parent) : QWidget(parent)
    {
        setMinimumSize(330, 352);
        setCursor(Qt::CrossCursor);
    }

    std::function<void(const QMarginsF&)> marginsChanged;

    void setPage(QImage image, const QSizeF& points)
    {
        m_image = std::move(image);
        m_size = points;
        update();
    }

    void setMargins(const QMarginsF& margins)
    {
        m_margins = margins;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), palette().alternateBase());
        if (m_image.isNull() || m_size.isEmpty())
            return;
        const QRectF page = pageRectangle();
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(page, m_image);

        const double x = page.width() / m_size.width();
        const double y = page.height() / m_size.height();
        const QRectF crop = page.adjusted(m_margins.left() * x, m_margins.top() * y,
                                         -m_margins.right() * x, -m_margins.bottom() * y);
        QPainterPath shade;
        shade.setFillRule(Qt::OddEvenFill);
        shade.addRect(page);
        if (!crop.isEmpty())
            shade.addRect(crop);
        painter.fillPath(shade, QColor(17, 26, 43, 145));
        if (!crop.isEmpty()) {
            painter.setPen(QPen(palette().highlight().color(), 2, Qt::DashLine));
            painter.drawRect(crop.adjusted(1, 1, -1, -1));
        }
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton && !m_image.isNull()
            && pageRectangle().contains(event->position())) {
            m_dragStart = event->position();
            event->accept();
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (m_dragStart && event->buttons().testFlag(Qt::LeftButton)) {
            applyDrag(event->position());
            event->accept();
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (m_dragStart && event->button() == Qt::LeftButton) {
            applyDrag(event->position());
            m_dragStart.reset();
            event->accept();
        }
    }

private:
    QRectF pageRectangle() const
    {
        const QSizeF fitted = m_size.scaled(size() - QSize(30, 30), Qt::KeepAspectRatio);
        QRectF page(QPointF(), fitted);
        page.moveCenter(QRectF(rect()).center());
        return page;
    }

    void applyDrag(const QPointF& point)
    {
        const QRectF page = pageRectangle();
        const QRectF keep = QRectF(*m_dragStart, point).normalized().intersected(page);
        if (keep.width() < 5 || keep.height() < 5 || !marginsChanged)
            return;
        const double x = m_size.width() / page.width();
        const double y = m_size.height() / page.height();
        marginsChanged(QMarginsF((keep.left() - page.left()) * x,
                                 (keep.top() - page.top()) * y,
                                 (page.right() - keep.right()) * x,
                                 (page.bottom() - keep.bottom()) * y));
    }

    QImage m_image;
    QSizeF m_size;
    QMarginsF m_margins;
    std::optional<QPointF> m_dragStart;
};

bool askCropMargins(QWidget* parent, PdfEditSession& session, const QList<int>& pages,
                    int focusedPage, QMarginsF* result)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(PageManagerDialog::tr("裁剪页面"));
    dialog.setObjectName(QStringLiteral("PageCrop"));
    dialog.resize(730, 500);
    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(18, 15, 18, 14);
    auto* title = new QLabel(PageManagerDialog::tr("裁剪页面"), &dialog);
    QFont heading = title->font();
    heading.setPointSizeF(qMax(16.0, heading.pointSizeF() + 4));
    heading.setBold(true);
    title->setFont(heading);
    layout->addWidget(title);
    auto* split = new QHBoxLayout;
    split->setSpacing(18);
    auto* preview = new CropPreview(&dialog);
    preview->setObjectName(QStringLiteral("CropPreview"));
    preview->setAccessibleName(PageManagerDialog::tr("裁剪预览"));
    split->addWidget(preview, 1);
    auto* controls = new QVBoxLayout;
    auto* form = new QFormLayout;
    form->setVerticalSpacing(8);
    split->addLayout(controls);
    auto* hint = new QLabel(PageManagerDialog::tr("在预览中拖出要保留的区域，也可直接输入边距。"), &dialog);
    hint->setWordWrap(true);
    hint->setMaximumWidth(200);
    controls->addWidget(hint);
    controls->addLayout(form);
    layout->addLayout(split, 1);

    auto* choice = new QComboBox(&dialog);
    QSizeF smallest;
    QString error;
    for (const int index : pages) {
        choice->addItem(PageManagerDialog::tr("第 %1 页").arg(index + 1), index);
        const QSizeF size = session.pageSize(index, &error);
        if (!size.isValid()) {
            QMessageBox::warning(parent, PageManagerDialog::tr("无法裁剪"), error);
            return false;
        }
        if (smallest.isEmpty())
            smallest = size;
        else
            smallest = QSizeF(qMin(smallest.width(), size.width()),
                              qMin(smallest.height(), size.height()));
    }
    choice->setCurrentIndex(qMax(0, choice->findData(focusedPage)));
    form->addRow(PageManagerDialog::tr("预览页"), choice);

    const auto spin = [&]() {
        auto* input = new QDoubleSpinBox(&dialog);
        input->setRange(0.0, 5000.0);
        input->setDecimals(1);
        input->setSuffix(PageManagerDialog::tr(" 毫米"));
        return input;
    };
    auto* left = spin();
    auto* top = spin();
    auto* right = spin();
    auto* bottom = spin();
    form->addRow(PageManagerDialog::tr("左边距"), left);
    form->addRow(PageManagerDialog::tr("上边距"), top);
    form->addRow(PageManagerDialog::tr("右边距"), right);
    form->addRow(PageManagerDialog::tr("下边距"), bottom);
    auto* summary = new QLabel(&dialog);
    summary->setWordWrap(true);
    summary->setObjectName(QStringLiteral("CropSummary"));
    controls->addWidget(summary);
    controls->setSpacing(12);
    controls->addStretch(1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    auto* apply = buttons->button(QDialogButtonBox::Ok);
    apply->setText(PageManagerDialog::tr("应用至 %1 页").arg(pages.size()));
    apply->setObjectName(QStringLiteral("PageEditorApply"));
    buttons->button(QDialogButtonBox::Cancel)->setText(PageManagerDialog::tr("取消"));
    auto* reset = buttons->addButton(PageManagerDialog::tr("重置边距"), QDialogButtonBox::ResetRole);
    layout->addWidget(buttons);

    QSizeF pageSize;
    const auto sync = [&]() {
        *result = QMarginsF(left->value(), top->value(), right->value(), bottom->value())
                  * pointsPerMillimeter;
        preview->setMargins(*result);
        const double horizontal = result->left() + result->right();
        const double vertical = result->top() + result->bottom();
        const bool valid = smallest.width() - horizontal >= 1 && smallest.height() - vertical >= 1;
        apply->setEnabled(valid);
        summary->setText(valid ? PageManagerDialog::tr("裁剪后  %1 × %2 毫米")
                                     .arg((pageSize.width() - horizontal) / pointsPerMillimeter, 0, 'f', 1)
                                     .arg((pageSize.height() - vertical) / pointsPerMillimeter, 0, 'f', 1)
                               : PageManagerDialog::tr("至少一页的裁剪区域过小。"));
    };
    const auto loadPreview = [&]() {
        const int index = choice->currentData().toInt();
        pageSize = session.pageSize(index, &error);
        preview->setPage(session.preview(index, {540, 650}, &error), pageSize);
        sync();
    };
    for (auto* input : {left, top, right, bottom})
        QObject::connect(input, &QDoubleSpinBox::valueChanged, &dialog, sync);
    preview->marginsChanged = [&](const QMarginsF& margins) {
        const QSignalBlocker lockLeft(left), lockTop(top), lockRight(right), lockBottom(bottom);
        left->setValue(margins.left() / pointsPerMillimeter);
        top->setValue(margins.top() / pointsPerMillimeter);
        right->setValue(margins.right() / pointsPerMillimeter);
        bottom->setValue(margins.bottom() / pointsPerMillimeter);
        sync();
    };
    QObject::connect(reset, &QPushButton::clicked, &dialog, [=]() {
        for (auto* input : {left, top, right, bottom})
            input->setValue(0);
    });
    QObject::connect(choice, &QComboBox::currentIndexChanged, &dialog, loadPreview);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.setStyleSheet(editorStyle(dialog.palette()));
    loadPreview();
    return dialog.exec() == QDialog::Accepted;
}

} // namespace

PageManagerDialog::PageManagerDialog(PdfEditSession& session, QWidget* parent, int currentPage)
    : QDialog(parent), m_session(session)
{
    setWindowTitle(tr("组织页面"));
    setObjectName(QStringLiteral("PageOrganizer"));
    resize(1120, 710);
    setMinimumSize(770, 520);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(22, 18, 22, 16);
    layout->setSpacing(13);
    auto* header = new QHBoxLayout;
    auto* title = new QLabel(tr("组织页面"), this);
    QFont heading = title->font();
    heading.setPointSizeF(qMax(17.0, heading.pointSizeF() + 7));
    heading.setBold(true);
    title->setFont(heading);
    header->addWidget(title);
    auto* fileName = new QLabel(this);
    fileName->setTextFormat(Qt::PlainText);
    const QString sourceName = QFileInfo(m_session.sourcePath()).fileName();
    fileName->setText(fileName->fontMetrics().elidedText(sourceName, Qt::ElideMiddle, 420));
    fileName->setToolTip(sourceName.toHtmlEscaped());
    header->addWidget(fileName);
    header->addStretch();
    m_selectionSummary = new QLabel(this);
    m_selectionSummary->setObjectName(QStringLiteral("PageSelectionSummary"));
    header->addWidget(m_selectionSummary);
    layout->addLayout(header);
    auto* body = new QHBoxLayout;
    body->setSpacing(16);
    layout->addLayout(body, 1);

    auto* sidebar = new QWidget(this);
    sidebar->setObjectName(QStringLiteral("PageSidebar"));
    sidebar->setFixedWidth(187);
    auto* side = new QVBoxLayout(sidebar);
    side->setContentsMargins(11, 11, 11, 11);
    side->setSpacing(7);
    body->addWidget(sidebar);
    auto* main = new QVBoxLayout;
    main->setSpacing(8);
    body->addLayout(main, 1);

    const auto section = [&](const QString& name) {
        auto* label = new QLabel(name, sidebar);
        QFont font = label->font();
        font.setBold(true);
        label->setFont(font);
        side->addWidget(label);
    };
    const auto button = [&](const QString& text, QBoxLayout* row = nullptr) {
        auto* action = new QPushButton(text, sidebar);
        action->setMinimumHeight(30);
        action->setAutoDefault(false);
        (row ? row : side)->addWidget(action);
        return action;
    };
    const auto row = [&]() {
        auto* item = new QHBoxLayout;
        item->setSpacing(6);
        side->addLayout(item);
        return item;
    };
    section(tr("调整页面"));
    auto* rotate = row();
    m_rotateLeft = button(tr("左旋"), rotate);
    m_rotateRight = button(tr("右旋"), rotate);
    m_crop = button(tr("裁剪…"));
    auto* move = row();
    m_moveUp = button(tr("上移"), move);
    m_moveDown = button(tr("下移"), move);
    m_moveTo = button(tr("移动到…"));
    side->addSpacing(10);
    section(tr("插入与提取"));
    m_insert = button(tr("插入 PDF…"));
    m_blank = button(tr("插入空白页"));
    m_blank->setToolTip(tr("在当前选中页之后插入同尺寸空白页。"));
    m_extract = button(tr("提取…"));
    m_delete = button(tr("删除"));
    side->addStretch(1);

    auto* selectors = new QHBoxLayout;
    auto* pageLabel = new QLabel(tr("页码"), this);
    selectors->addWidget(pageLabel);
    m_range = new QLineEdit(this);
    m_range->setObjectName(QStringLiteral("PageRange"));
    m_range->setPlaceholderText(tr("例如 1–4, 7, 10"));
    m_range->installEventFilter(this);
    pageLabel->setBuddy(m_range);
    selectors->addWidget(m_range, 1);
    auto* select = new QPushButton(tr("选择"), this);
    select->setAutoDefault(false);
    selectors->addWidget(select);
    auto* presets = new QComboBox(this);
    presets->setObjectName(QStringLiteral("PageSelectionPresets"));
    presets->setAccessibleName(tr("快速选择页码"));
    presets->addItems({tr("快速选择"), tr("全部页面"), tr("奇数页"), tr("偶数页")});
    selectors->addWidget(presets);
    main->addLayout(selectors);

    m_rangeError = new QLabel(this);
    m_rangeError->setWordWrap(true);
    m_rangeError->hide();
    main->addWidget(m_rangeError);
    m_pages = new PageGrid(this, m_session.canEdit(), [this](int before) { moveSelectionBefore(before); });
    m_pages->setObjectName(QStringLiteral("EditablePageGrid"));
    m_pages->setAccessibleName(tr("PDF 页面缩略图"));
    m_pages->setViewMode(QListView::IconMode);
    m_pages->setGridSize(pageCell);
    m_pages->setResizeMode(QListView::Adjust);
    m_pages->setMovement(QListView::Static);
    m_pages->setWrapping(true);
    m_pages->setUniformItemSizes(true);
    m_pages->setLayoutMode(QListView::Batched);
    m_pages->setVerticalScrollMode(QListView::ScrollPerPixel);
    m_pages->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_pages->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_pages->setItemDelegate(new PageThumbnailDelegate(m_pages,
        [this](int page) { return thumbnail(page); }));
    main->addWidget(m_pages, 1);
    auto* hint = new QLabel(tr("拖动缩略图可重排。按 Ctrl 或 Shift 选择多页。"), this);
    main->addWidget(hint);

    auto* footer = new QHBoxLayout;
    m_undo = new QPushButton(tr("撤销"), this);
    m_undo->setAutoDefault(false);
    footer->addWidget(m_undo);
    m_redo = new QPushButton(tr("重做"), this);
    m_redo->setObjectName(QStringLiteral("PageEditorRedo"));
    m_redo->setAutoDefault(false);
    footer->addWidget(m_redo);
    footer->addStretch();
    auto* box = new QDialogButtonBox(QDialogButtonBox::Ok, this);
    box->button(QDialogButtonBox::Ok)->setText(tr("完成"));
    box->button(QDialogButtonBox::Ok)->setObjectName(QStringLiteral("PageEditorApply"));
    box->button(QDialogButtonBox::Ok)->setAutoDefault(false);
    box->button(QDialogButtonBox::Ok)->setDefault(false);
    footer->addWidget(box);
    layout->addLayout(footer);

    connect(box, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(m_rotateLeft, &QPushButton::clicked, this, [this] { rotateSelected(-90); });
    connect(m_rotateRight, &QPushButton::clicked, this, [this] { rotateSelected(90); });
    connect(m_delete, &QPushButton::clicked, this, &PageManagerDialog::deleteSelected);
    connect(m_moveUp, &QPushButton::clicked, this, [this] { moveSelected(-1); });
    connect(m_moveDown, &QPushButton::clicked, this, [this] { moveSelected(1); });
    connect(m_moveTo, &QPushButton::clicked, this, &PageManagerDialog::chooseMoveDestination);
    connect(m_insert, &QPushButton::clicked, this, &PageManagerDialog::insertPdf);
    connect(m_blank, &QPushButton::clicked, this, &PageManagerDialog::insertBlank);
    connect(m_extract, &QPushButton::clicked, this, &PageManagerDialog::extractSelected);
    connect(m_crop, &QPushButton::clicked, this, &PageManagerDialog::cropSelected);
    connect(m_undo, &QPushButton::clicked, this, [this] { stepHistory(false); });
    connect(m_redo, &QPushButton::clicked, this, [this] { stepHistory(true); });
    connect(m_pages, &QListWidget::itemSelectionChanged, this, &PageManagerDialog::updateButtons);
    connect(select, &QPushButton::clicked, this, &PageManagerDialog::applyPageRange);
    connect(m_range, &QLineEdit::returnPressed, this, &PageManagerDialog::applyPageRange);
    connect(m_range, &QLineEdit::textEdited, m_rangeError, &QLabel::hide);
    connect(presets, &QComboBox::activated, this, [this, presets](int choice) {
        QList<int> pages;
        for (int page = 0; page < m_pages->count(); ++page) {
            if (choice == 1 || (choice == 2 && page % 2 == 0)
                            || (choice == 3 && page % 2 == 1))
                pages.append(page);
        }
        if (choice) {
            selectPages(pages, pages.isEmpty() ? focusedPage() : pages.constFirst());
            m_range->clear();
            m_rangeError->hide();
        }
        presets->setCurrentIndex(0);
    });
    auto* undo = new QShortcut(QKeySequence::Undo, this);
    connect(undo, &QShortcut::activated, m_undo, &QPushButton::click);
    auto* redo = new QShortcut(QKeySequence::Redo, this);
    connect(redo, &QShortcut::activated, m_redo, &QPushButton::click);
    auto* remove = new QShortcut(QKeySequence::Delete, m_pages);
    remove->setContext(Qt::WidgetWithChildrenShortcut);
    connect(remove, &QShortcut::activated, m_delete, &QPushButton::click);

    m_thumbnailTimer.setSingleShot(true);
    connect(&m_thumbnailTimer, &QTimer::timeout, this, &PageManagerDialog::renderThumbnail);
    setStyleSheet(editorStyle(palette()));
    refreshPages(currentPage);
}

QList<int> PageManagerDialog::selectedPages() const
{
    QList<int> pages;
    const QList<QListWidgetItem*> items = m_pages->selectedItems();
    for (const QListWidgetItem* item : items)
        pages.append(m_pages->row(item));
    std::sort(pages.begin(), pages.end());
    return pages;
}

int PageManagerDialog::focusedPage() const
{
    return qMax(0, m_pages->currentRow());
}

bool PageManagerDialog::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_range && event->type() == QEvent::KeyPress) {
        auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
            applyPageRange();
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}

void PageManagerDialog::refreshPages(int selectPage, const QList<int>& selection)
{
    const int count = m_session.pageCount();
    const int current = qBound(0, selectPage >= 0 ? selectPage : focusedPage(), qMax(0, count - 1));
    m_thumbnailTimer.stop();
    m_thumbnails.clear();
    m_pendingThumbnails.clear();
    m_failedThumbnails.clear();
    {
        const QSignalBlocker blocker(m_pages);
        m_pages->clear();
        for (int i = 0; i < count; ++i) {
            const QString label = tr("第 %1 页").arg(i + 1);
            auto* item = new QListWidgetItem(label, m_pages);
            item->setToolTip(label);
        }
    }
    selectPages(selection.isEmpty() ? QList<int>{current} : selection, current);
}

void PageManagerDialog::selectPages(const QList<int>& pages, int focus)
{
    {
        const QSignalBlocker blocker(m_pages);
        m_pages->clearSelection();
        for (const int page : pages) {
            if (auto* item = m_pages->item(page))
                item->setSelected(true);
        }
        m_pages->setCurrentRow(focus, QItemSelectionModel::NoUpdate);
    }
    if (auto* item = m_pages->currentItem())
        m_pages->scrollToItem(item);
    updateButtons();
}

void PageManagerDialog::applyPageRange()
{
    static const QRegularExpression part(
        QStringLiteral(R"(^\s*(\d+)\s*(?:[-–—]\s*(\d+)\s*)?$)"));
    const int count = m_session.pageCount();
    const QStringList tokens = m_range->text().split(QRegularExpression(QStringLiteral("[,，、]")));
    QSet<int> matches;
    for (const QString& token : tokens) {
        const auto match = part.match(token);
        bool firstOk = false;
        bool lastOk = true;
        const int first = match.captured(1).toInt(&firstOk);
        const int last = match.captured(2).isEmpty() ? first : match.captured(2).toInt(&lastOk);
        if (!match.hasMatch() || !firstOk || !lastOk || first <= 0 || last < first || last > count) {
            m_rangeError->setText(tr("请输入 1 到 %1 之间的页码或页码范围。").arg(count));
            m_rangeError->show();
            m_range->setFocus();
            return;
        }
        for (int page = first - 1; page < last; ++page)
            matches.insert(page);
    }
    QList<int> pages = matches.values();
    std::sort(pages.begin(), pages.end());
    selectPages(pages, pages.constFirst());
    m_rangeError->hide();
}

QIcon PageManagerDialog::thumbnail(int page)
{
    if (const auto* icon = m_thumbnails.object(page))
        return *icon;
    if (isVisible() && !m_failedThumbnails.contains(page) && !m_pendingThumbnails.contains(page)) {
        if (m_pendingThumbnails.size() == 48)
            m_pendingThumbnails.removeFirst();
        m_pendingThumbnails.append(page);
        if (!m_thumbnailTimer.isActive())
            m_thumbnailTimer.start(0);
    }
    return {};
}

void PageManagerDialog::renderThumbnail()
{
    if (!isVisible() || m_pendingThumbnails.isEmpty())
        return;
    const int page = m_pendingThumbnails.takeFirst();
    auto* item = m_pages->item(page);
    if (item && m_pages->visualItemRect(item).intersects(m_pages->viewport()->rect())) {
        QString error;
        QImage image = m_session.preview(page, thumbnailSize * 2, &error);
        if (image.isNull()) {
            m_failedThumbnails.insert(page);
            item->setToolTip(error.toHtmlEscaped());
        } else {
            const qreal scale = qBound(1.0, devicePixelRatioF(), 2.0);
            image.setDevicePixelRatio(scale);
            m_thumbnails.insert(page, new QIcon(QPixmap::fromImage(image)));
        }
        m_pages->viewport()->update(m_pages->visualItemRect(item));
    }
    if (!m_pendingThumbnails.isEmpty())
        m_thumbnailTimer.start(0);
}

void PageManagerDialog::updateButtons()
{
    const QList<int> pages = selectedPages();
    const bool hasSelection = !pages.isEmpty();
    const bool canEdit = m_session.canEdit();

    m_rotateLeft->setEnabled(canEdit && hasSelection);
    m_rotateRight->setEnabled(canEdit && hasSelection);
    m_delete->setEnabled(canEdit && hasSelection && pages.size() < m_session.pageCount());
    m_moveUp->setEnabled(canEdit && pages.size() == 1 && pages.constFirst() > 0);
    m_moveDown->setEnabled(canEdit && pages.size() == 1 &&
                           pages.constFirst() < m_session.pageCount() - 1);
    m_moveTo->setEnabled(canEdit && hasSelection && pages.size() < m_session.pageCount());
    m_insert->setEnabled(canEdit);
    m_blank->setEnabled(canEdit);
    m_extract->setEnabled(hasSelection && m_session.canExtract());
    m_crop->setEnabled(canEdit && hasSelection);
    m_undo->setEnabled(m_session.canUndo());
    m_redo->setEnabled(m_session.canRedo());
    m_selectionSummary->setText(tr("已选 %1 页  /  共 %2 页")
                                    .arg(pages.size()).arg(m_session.pageCount()));
}

void PageManagerDialog::rotateSelected(int degrees)
{
    const QList<int> pages = selectedPages();
    QString error;
    if (!m_session.rotatePages(pages, degrees, &error)) {
        QMessageBox::warning(this, tr("旋转失败"), error);
        return;
    }
    refreshPages(focusedPage(), pages);
}

void PageManagerDialog::deleteSelected()
{
    const QList<int> pages = selectedPages();
    if (pages.isEmpty())
        return;

    const auto answer = QMessageBox::question(
        this, tr("删除页面"),
        tr("确定删除选中的 %1 页吗？").arg(pages.size()),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes)
        return;

    QString error;
    if (!m_session.deletePages(pages, &error)) {
        QMessageBox::warning(this, tr("删除失败"), error);
        return;
    }
    refreshPages(std::max(0, pages.constFirst() - 1));
}

void PageManagerDialog::moveSelected(int delta)
{
    const QList<int> pages = selectedPages();
    if (pages.size() != 1)
        return;
    const int from = pages.constFirst();
    const int to = from + delta;

    moveSelectionBefore(delta < 0 ? to : to + 1);
}

void PageManagerDialog::chooseMoveDestination()
{
    bool accepted = false;
    const int page = QInputDialog::getInt(this, tr("移动页面"),
        tr("移到第几页之前？输入 %1 可移到末尾。").arg(m_session.pageCount() + 1),
        focusedPage() + 1, 1, m_session.pageCount() + 1, 1, &accepted);
    if (accepted)
        moveSelectionBefore(page - 1);
}

void PageManagerDialog::moveSelectionBefore(int beforePage)
{
    const QList<int> pages = selectedPages();
    if (pages.isEmpty())
        return;
    QString error;
    if (!m_session.movePages(pages, beforePage, &error)) {
        QMessageBox::warning(this, tr("移动失败"), error);
        return;
    }
    const int start = beforePage
        - int(std::lower_bound(pages.cbegin(), pages.cend(), beforePage) - pages.cbegin());
    QList<int> moved;
    for (qsizetype i = 0; i < pages.size(); ++i)
        moved.append(start + int(i));
    refreshPages(start, moved);
}

void PageManagerDialog::insertBlank()
{
    const int page = focusedPage();
    QString error;
    const QSizeF size = m_session.pageSize(page, &error);
    if (size.isEmpty() || !m_session.insertBlankPage(page + 1, size, &error)) {
        QMessageBox::warning(this, tr("插入空白页失败"), error);
        return;
    }
    refreshPages(page + 1);
}

void PageManagerDialog::insertPdf()
{
    const QString path = QFileDialog::getOpenFileName(this, tr("插入 PDF"), QString(),
                                                      tr("PDF 文件 (*.pdf)"));
    if (path.isEmpty())
        return;

    QString password;
    QString error;
    // 先尝试空密码。只有「需要密码」时才询问；文件损坏或不是 PDF 时直接报错，
    // 否则密码框会掩盖真正的问题。
    PdfEditSession probe;
    if (!probe.open(path, password, &error)) {
        if (!error.contains(tr("密码"))) {
            QMessageBox::warning(this, tr("插入失败"), error);
            return;
        }
        bool ok = false;
        password = QInputDialog::getText(this, tr("插入 PDF"), tr("该 PDF 需要密码："),
                                         QLineEdit::Password, QString(), &ok);
        if (!ok)
            return;
        if (!probe.open(path, password, &error)) {
            QMessageBox::warning(this, tr("插入失败"), error);
            return;
        }
    }

    const QList<int> pages = selectedPages();
    const int at = pages.isEmpty() ? m_session.pageCount() : pages.constFirst();
    if (!m_session.insertPdf(path, password, at, &error)) {
        QMessageBox::warning(this, tr("插入失败"), error);
        return;
    }
    refreshPages(at);
}

void PageManagerDialog::extractSelected()
{
    const QList<int> pages = selectedPages();
    if (pages.isEmpty())
        return;

    const QString path = QFileDialog::getSaveFileName(this, tr("提取页面"), QString(),
                                                      tr("PDF 文件 (*.pdf)"));
    if (path.isEmpty())
        return;

    QString error;
    if (!m_session.extractPages(pages, path, &error)) {
        QMessageBox::warning(this, tr("提取失败"), error);
        return;
    }
    QMessageBox::information(this, tr("提取页面"),
                             tr("已提取 %1 页到：\n%2").arg(pages.size()).arg(path));
}

void PageManagerDialog::cropSelected()
{
    const QList<int> pages = selectedPages();
    if (pages.isEmpty())
        return;

    QMarginsF margins;
    if (!askCropMargins(this, m_session, pages, focusedPage(), &margins))
        return;

    QString error;
    if (!m_session.cropPages(pages, margins.left(), margins.top(), margins.right(),
                             margins.bottom(), &error)) {
        QMessageBox::warning(this, tr("裁剪失败"), error);
        return;
    }
    refreshPages(focusedPage(), pages);
}

void PageManagerDialog::stepHistory(bool redo)
{
    QString error;
    const bool restored = redo ? m_session.redo(&error) : m_session.undo(&error);
    if (!restored) {
        QMessageBox::warning(this, redo ? tr("重做失败") : tr("撤销失败"), error);
        return;
    }
    refreshPages(focusedPage());
}

} // namespace Reader
