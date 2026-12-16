#include "hex_viewer.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "quick_action_icons.hpp"

#include <QAbstractScrollArea>
#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QScrollBar>
#include <QShortcut>
#include <QStyle>
#include <QVBoxLayout>
#include <algorithm>

namespace quesail::ui {
namespace {

constexpr int kMaxAllowedDisplayBytes = 4 * 1024 * 1024;
constexpr int kMaxSearchMatches = 4096;
constexpr int kOffsetDigits = 8;

QColor resolveToken(const QString &primaryHex, const QString &fallbackHex) {
    QColor c(primaryHex);
    if (!c.isValid())
        c = QColor(fallbackHex);
    return c;
}

bool isPrintableAscii(unsigned char b) {
    return b >= 0x20 && b <= 0x7E;
}

QString formatByteHex(unsigned char b) {
    static const char kDigits[] = "0123456789ABCDEF";
    QString s(2, QLatin1Char('0'));
    s[0] = QLatin1Char(kDigits[(b >> 4) & 0x0F]);
    s[1] = QLatin1Char(kDigits[b & 0x0F]);
    return s;
}

} // namespace

class HexViewerWidget::Canvas final : public QAbstractScrollArea {
public:
    explicit Canvas(HexViewerWidget *owner) : QAbstractScrollArea(owner), owner_(owner) {
        setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        setFocusPolicy(Qt::StrongFocus);
        setFrameShape(QFrame::StyledPanel);
        verticalScrollBar()->setSingleStep(1);
        horizontalScrollBar()->setSingleStep(24);
        recalculateMetrics();
        refreshTheme();
    }

    void recalculateMetrics() {
        const QFontMetrics fm(font());
        charW_ = std::max(6, fm.horizontalAdvance(QLatin1Char('M')));
        lineH_ = std::max(16, fm.height() + 4);
        offsetX_ = 10;
        offsetColW_ = kOffsetDigits * charW_ + 16;
        hexX_ = offsetX_ + offsetColW_ + 12;
        // 16 bytes: "XX " per byte + extra 1-char mid-gap after byte 7
        hexColW_ = (HexViewerWidget::kBytesPerRow * 3) * charW_ + charW_;
        asciiX_ = hexX_ + hexColW_ + 14;
        asciiColW_ = HexViewerWidget::kBytesPerRow * charW_ + 12;
        totalContentW_ = asciiX_ + asciiColW_ + 12;
        updateScrollBars();
        viewport()->update();
    }

    void updateScrollBars() {
        const int rows = owner_->rowCount();
        const int visibleRows = std::max(1, (viewport()->height() - headerHeight()) / lineH_);
        verticalScrollBar()->setRange(0, std::max(0, rows - visibleRows));
        verticalScrollBar()->setPageStep(visibleRows);
        horizontalScrollBar()->setRange(0, std::max(0, totalContentW_ - viewport()->width()));
        horizontalScrollBar()->setPageStep(viewport()->width());
    }

    void scrollToByte(int byteIndex) {
        if (byteIndex < 0 || byteIndex >= owner_->data_.size())
            return;
        const int row = byteIndex / HexViewerWidget::kBytesPerRow;
        const int visibleRows = std::max(1, (viewport()->height() - headerHeight()) / lineH_);
        const int topRow = verticalScrollBar()->value();
        if (row < topRow)
            verticalScrollBar()->setValue(row);
        else if (row >= topRow + visibleRows)
            verticalScrollBar()->setValue(std::max(0, row - visibleRows + 1));
        viewport()->update();
    }

    void refreshTheme() {
        const auto spec = quesail::activeThemeSpec();
        const auto &ed = spec.editor;
        QPalette pal = palette();
        pal.setColor(QPalette::Base, resolveToken(ed.background, spec.colors.bgSurface));
        pal.setColor(QPalette::Text, resolveToken(ed.foreground, spec.colors.textPrimary));
        pal.setColor(QPalette::Highlight, resolveToken(ed.selectionBg, spec.colors.accent));
        pal.setColor(QPalette::HighlightedText, resolveToken(ed.selectionFg, spec.colors.textSelected));
        setPalette(pal);
        viewport()->update();
    }

protected:
    int headerHeight() const { return lineH_ + 4; }

    void resizeEvent(QResizeEvent *event) override {
        QAbstractScrollArea::resizeEvent(event);
        updateScrollBars();
    }

    void changeEvent(QEvent *event) override {
        QAbstractScrollArea::changeEvent(event);
        if (event && event->type() == QEvent::FontChange)
            recalculateMetrics();
    }

    void keyPressEvent(QKeyEvent *event) override {
        if (event && event->matches(QKeySequence::Copy)) {
            owner_->copyHex();
            event->accept();
            return;
        }
        QAbstractScrollArea::keyPressEvent(event);
    }

    void mousePressEvent(QMouseEvent *event) override {
        if (!event || event->button() != Qt::LeftButton) {
            QAbstractScrollArea::mousePressEvent(event);
            return;
        }
        const int idx = hitTestByte(event->pos());
        if (idx >= 0) {
            dragging_ = true;
            dragAnchor_ = idx;
            owner_->syncSelectionRange(idx, idx);
            viewport()->update();
        }
    }

    void mouseMoveEvent(QMouseEvent *event) override {
        if (!dragging_ || !event)
            return;
        const int idx = hitTestByte(event->pos());
        if (idx >= 0) {
            owner_->syncSelectionRange(std::min(dragAnchor_, idx), std::max(dragAnchor_, idx));
            viewport()->update();
        }
    }

    void mouseReleaseEvent(QMouseEvent *event) override {
        dragging_ = false;
        QAbstractScrollArea::mouseReleaseEvent(event);
    }

    void paintEvent(QPaintEvent *event) override {
        Q_UNUSED(event);
        const auto spec = quesail::activeThemeSpec();
        const auto &c = spec.colors;
        const auto &ed = spec.editor;

        const QColor bg = resolveToken(ed.background, c.bgSurface);
        const QColor headerBg = resolveToken(ed.gutterBg, c.bgPanelHeader);
        const QColor headerFg = resolveToken(c.textSecondary, ed.gutterText);
        const QColor gutterBg = resolveToken(ed.gutterBg, c.bgPanelHeader);
        const QColor offsetFg = resolveToken(ed.gutterText, c.textMuted);
        const QColor sepColor = resolveToken(c.borderSubtle, c.border);
        const QColor fg = resolveToken(ed.foreground, c.textPrimary);
        const QColor zeroFg = resolveToken(ed.comment, c.textMuted);
        const QColor asciiFg = resolveToken(ed.stringLiteral, fg.name());
        const QColor selBg = resolveToken(ed.selectionBg, c.bgSelected);
        const QColor selFg = resolveToken(ed.selectionFg, c.textSelected);
        const QColor matchBg = resolveToken(ed.pairBg, c.bgSelected);
        const QColor activeMatchBg = resolveToken(c.accentSoft, c.bgSelectedStrong);
        const QColor activeMatchBorder = resolveToken(c.accentBorder, c.accent);

        QPainter p(viewport());
        p.setFont(font());
        p.fillRect(viewport()->rect(), bg);

        const int hScroll = horizontalScrollBar()->value();
        p.translate(-hScroll, 0);

        const int hdrH = headerHeight();
        p.fillRect(0, 0, std::max(viewport()->width() + hScroll, totalContentW_), hdrH, headerBg);
        p.setPen(sepColor);
        p.drawLine(0, hdrH - 1, std::max(viewport()->width() + hScroll, totalContentW_), hdrH - 1);

        // Header labels
        p.setPen(headerFg);
        p.drawText(offsetX_, 0, offsetColW_, hdrH, Qt::AlignLeft | Qt::AlignVCenter,
                   QStringLiteral("Offset"));
        p.drawText(hexX_, 0, hexColW_, hdrH, Qt::AlignLeft | Qt::AlignVCenter,
                   QStringLiteral("00 01 02 03 04 05 06 07  08 09 0A 0B 0C 0D 0E 0F"));
        p.drawText(asciiX_, 0, asciiColW_, hdrH, Qt::AlignLeft | Qt::AlignVCenter,
                   QStringLiteral("ASCII"));

        // Gutter background
        p.fillRect(0, hdrH, hexX_ - 8, viewport()->height() - hdrH, gutterBg);
        p.setPen(sepColor);
        p.drawLine(hexX_ - 8, 0, hexX_ - 8, viewport()->height());
        p.drawLine(asciiX_ - 8, 0, asciiX_ - 8, viewport()->height());

        const int totalBytes = owner_->data_.size();
        const int totalRows = owner_->rowCount();
        if (totalBytes == 0 || totalRows == 0) {
            p.setPen(offsetFg);
            p.drawText(hexX_, hdrH + 16, 300, lineH_, Qt::AlignLeft | Qt::AlignVCenter,
                       quesail::trText(QStringLiteral("(空二进制数据)")));
            return;
        }

        const int firstRow = verticalScrollBar()->value();
        const int visibleRows = (viewport()->height() - hdrH) / lineH_ + 2;
        const int endRow = std::min(totalRows, firstRow + visibleRows);

        const int activeMatchStart =
            (owner_->currentMatch_ >= 0 && owner_->currentMatch_ < owner_->matches_.size())
                ? owner_->matches_.at(owner_->currentMatch_)
                : -1;
        const int activeMatchEnd =
            (activeMatchStart >= 0) ? activeMatchStart + owner_->matchLength_ - 1 : -1;

        for (int row = firstRow; row < endRow; ++row) {
            const int y = hdrH + (row - firstRow) * lineH_;
            const int baseOffset = row * HexViewerWidget::kBytesPerRow;

            // Offset
            const QString offText =
                QStringLiteral("%1").arg(baseOffset, kOffsetDigits, 16, QLatin1Char('0')).toUpper();
            p.setPen(offsetFg);
            p.drawText(offsetX_, y, offsetColW_, lineH_, Qt::AlignLeft | Qt::AlignVCenter, offText);

            const int count = std::min(HexViewerWidget::kBytesPerRow, totalBytes - baseOffset);
            for (int col = 0; col < count; ++col) {
                const int byteIdx = baseOffset + col;
                const unsigned char b = static_cast<unsigned char>(owner_->data_.at(byteIdx));
                const int midGap = (col >= 8) ? charW_ : 0;
                const int bx = hexX_ + col * (3 * charW_) + midGap;
                const int ax = asciiX_ + col * charW_;

                const bool isSelected = (owner_->selStart_ >= 0 &&
                                         byteIdx >= owner_->selStart_ && byteIdx <= owner_->selEnd_);
                const bool isActiveMatch = (activeMatchStart >= 0 &&
                                            byteIdx >= activeMatchStart && byteIdx <= activeMatchEnd);
                const bool isAnyMatch = !isActiveMatch && isByteInMatches(byteIdx);

                const QRect hexCellRect(bx - 1, y + 1, 2 * charW_ + 2, lineH_ - 2);
                const QRect asciiCellRect(ax, y + 1, charW_, lineH_ - 2);

                if (isSelected) {
                    p.fillRect(hexCellRect, selBg);
                    p.fillRect(asciiCellRect, selBg);
                } else if (isActiveMatch) {
                    p.fillRect(hexCellRect, activeMatchBg);
                    p.fillRect(asciiCellRect, activeMatchBg);
                    p.setPen(activeMatchBorder);
                    p.drawRect(hexCellRect.adjusted(0, 0, -1, -1));
                } else if (isAnyMatch) {
                    p.fillRect(hexCellRect, matchBg);
                    p.fillRect(asciiCellRect, matchBg);
                }

                // Draw Hex byte
                p.setPen(isSelected ? selFg : (b == 0 ? zeroFg : fg));
                p.drawText(bx, y, 2 * charW_, lineH_, Qt::AlignLeft | Qt::AlignVCenter,
                           formatByteHex(b));

                // Draw ASCII char
                const bool printable = isPrintableAscii(b);
                p.setPen(isSelected ? selFg : (printable ? asciiFg : zeroFg));
                const QString ch = printable ? QString(QChar::fromLatin1(static_cast<char>(b)))
                                             : QStringLiteral(".");
                p.drawText(ax, y, charW_, lineH_, Qt::AlignCenter, ch);
            }
        }
    }

private:
    bool isByteInMatches(int byteIdx) const {
        if (owner_->matches_.isEmpty() || owner_->matchLength_ <= 0)
            return false;
        auto it = std::upper_bound(owner_->matches_.cbegin(), owner_->matches_.cend(), byteIdx);
        if (it == owner_->matches_.cbegin())
            return false;
        --it;
        return byteIdx < (*it + owner_->matchLength_);
    }

    int hitTestByte(const QPoint &pos) const {
        const int totalBytes = owner_->data_.size();
        if (totalBytes <= 0)
            return -1;
        const int hdrH = headerHeight();
        if (pos.y() < hdrH)
            return -1;
        const int row = verticalScrollBar()->value() + (pos.y() - hdrH) / lineH_;
        if (row < 0 || row >= owner_->rowCount())
            return -1;
        const int x = pos.x() + horizontalScrollBar()->value();
        int col = -1;
        if (x >= hexX_ && x < hexX_ + hexColW_) {
            const int rel = x - hexX_;
            const int midStart = 8 * (3 * charW_);
            const int adjusted = (rel >= midStart + charW_) ? (rel - charW_) : rel;
            col = qBound(0, adjusted / (3 * charW_), HexViewerWidget::kBytesPerRow - 1);
        } else if (x >= asciiX_ && x < asciiX_ + asciiColW_) {
            col = qBound(0, (x - asciiX_) / charW_, HexViewerWidget::kBytesPerRow - 1);
        }
        if (col < 0)
            return -1;
        const int byteIdx = row * HexViewerWidget::kBytesPerRow + col;
        return (byteIdx < totalBytes) ? byteIdx : -1;
    }

    HexViewerWidget *owner_ = nullptr;
    int charW_ = 8;
    int lineH_ = 18;
    int offsetX_ = 10;
    int offsetColW_ = 80;
    int hexX_ = 102;
    int hexColW_ = 400;
    int asciiX_ = 516;
    int asciiColW_ = 140;
    int totalContentW_ = 668;
    bool dragging_ = false;
    int dragAnchor_ = -1;
};

HexViewerWidget::HexViewerWidget(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("hexViewerWidget"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);

    auto *toolbar = new QWidget(this);
    auto *bar = new QHBoxLayout(toolbar);
    quesail::ui::compactToolbarRow(bar, 0, 0, 0);

    searchMode_ = new Select(toolbar);
    searchMode_->setObjectName(QStringLiteral("hexSearchMode"));
    searchMode_->addItem(QStringLiteral("Hex 字节"), true);
    searchMode_->addItem(QStringLiteral("ASCII 文本"), false);

    searchInput_ = new TextInput(toolbar);
    searchInput_->setObjectName(QStringLiteral("hexSearchInput"));
    searchInput_->setPlaceholderText(QStringLiteral("检索 Hex（如 FF D8）或 ASCII"));
    searchInput_->setClearButtonEnabled(true);

    prevBtn_ = new Button(QStringLiteral("上一个"), QStringLiteral("hexFindPrev"),
                          QuickActionIcon::Previous, toolbar);
    nextBtn_ = new Button(QStringLiteral("下一个"), QStringLiteral("hexFindNext"),
                          QuickActionIcon::Next, toolbar);
    clearSearchBtn_ = new Button(QStringLiteral("清除"), QStringLiteral("hexClearSearch"),
                                 QuickActionIcon::Close, toolbar);
    copyHexBtn_ = new Button(QStringLiteral("复制 Hex"), QStringLiteral("hexCopyHex"),
                             QuickActionIcon::Copy, toolbar);
    copyAsciiBtn_ = new Button(QStringLiteral("复制 ASCII"), QStringLiteral("hexCopyAscii"),
                               QuickActionIcon::Copy, toolbar);

    summaryLabel_ = new QLabel(toolbar);
    summaryLabel_->setObjectName(QStringLiteral("muted"));
    summaryLabel_->setTextFormat(Qt::PlainText);

    bar->addWidget(searchMode_);
    bar->addWidget(searchInput_, 1);
    bar->addWidget(prevBtn_);
    bar->addWidget(nextBtn_);
    bar->addWidget(clearSearchBtn_);
    bar->addWidget(copyHexBtn_);
    bar->addWidget(copyAsciiBtn_);
    bar->addWidget(summaryLabel_);
    root->addWidget(toolbar);

    canvas_ = new Canvas(this);
    canvas_->setObjectName(QStringLiteral("hexViewerCanvas"));
    root->addWidget(canvas_, 1);

    statusLabel_ = new QLabel(this);
    statusLabel_->setObjectName(QStringLiteral("hexViewerStatus"));
    statusLabel_->setTextFormat(Qt::PlainText);
    root->addWidget(statusLabel_);

    connect(nextBtn_, &QToolButton::clicked, this, [this] { runSearch(false); });
    connect(prevBtn_, &QToolButton::clicked, this, [this] { runSearch(true); });
    connect(clearSearchBtn_, &QToolButton::clicked, this, &HexViewerWidget::clearSearch);
    connect(searchInput_, &QLineEdit::returnPressed, this, [this] { runSearch(false); });
    connect(copyHexBtn_, &QToolButton::clicked, this, &HexViewerWidget::copyHex);
    connect(copyAsciiBtn_, &QToolButton::clicked, this, &HexViewerWidget::copyAscii);

    auto *findShortcut = new QShortcut(QKeySequence::Find, this);
    findShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(findShortcut, &QShortcut::activated, this, [this] {
        searchInput_->setFocus();
        searchInput_->selectAll();
    });

    quesail::ui::bindThemeRefresh(this, [this] { refreshTheme(); });
    updateStatusLabel();
}

HexViewerWidget::~HexViewerWidget() = default;

void HexViewerWidget::setMaxDisplayBytes(int maxBytes) {
    maxDisplayBytes_ = qBound(256, maxBytes, kMaxAllowedDisplayBytes);
}

void HexViewerWidget::setData(const QByteArray &data) {
    totalBytes_ = data.size();
    truncated_ = data.size() > maxDisplayBytes_;
    data_ = truncated_ ? data.left(maxDisplayBytes_) : data;
    matches_.clear();
    matchLength_ = 0;
    currentMatch_ = -1;
    selStart_ = -1;
    selEnd_ = -1;
    if (canvas_) {
        canvas_->updateScrollBars();
        canvas_->viewport()->update();
    }
    updateStatusLabel();
}

void HexViewerWidget::clear() {
    setData({});
}

int HexViewerWidget::rowCount() const {
    if (data_.isEmpty())
        return 0;
    return (data_.size() + kBytesPerRow - 1) / kBytesPerRow;
}

QString HexViewerWidget::formatRowText(int rowIndex) const {
    if (rowIndex < 0 || rowIndex >= rowCount())
        return {};
    const int base = rowIndex * kBytesPerRow;
    const int count = std::min(kBytesPerRow, int(data_.size()) - base);
    QString out = QStringLiteral("%1  ").arg(base, kOffsetDigits, 16, QLatin1Char('0')).toUpper();
    QString ascii;
    ascii.reserve(count);
    for (int i = 0; i < kBytesPerRow; ++i) {
        if (i == 8)
            out.append(QLatin1Char(' '));
        if (i < count) {
            const unsigned char b = static_cast<unsigned char>(data_.at(base + i));
            out.append(formatByteHex(b));
            out.append(QLatin1Char(' '));
            ascii.append(isPrintableAscii(b) ? QChar::fromLatin1(static_cast<char>(b)) : QLatin1Char('.'));
        } else {
            out.append(QStringLiteral("   "));
        }
    }
    out.append(QStringLiteral(" | "));
    out.append(ascii);
    return out;
}

QString HexViewerWidget::selectedHex() const {
    if (data_.isEmpty())
        return {};
    const int from = (selStart_ >= 0 && selEnd_ >= selStart_) ? selStart_ : 0;
    const int to = (selStart_ >= 0 && selEnd_ >= selStart_)
        ? std::min(selEnd_, int(data_.size()) - 1)
        : (int(data_.size()) - 1);
    QStringList bytes;
    bytes.reserve(to - from + 1);
    for (int i = from; i <= to; ++i)
        bytes.append(formatByteHex(static_cast<unsigned char>(data_.at(i))));
    return bytes.join(QLatin1Char(' '));
}

QString HexViewerWidget::selectedAscii() const {
    if (data_.isEmpty())
        return {};
    const int from = (selStart_ >= 0 && selEnd_ >= selStart_) ? selStart_ : 0;
    const int to = (selStart_ >= 0 && selEnd_ >= selStart_)
        ? std::min(selEnd_, int(data_.size()) - 1)
        : (int(data_.size()) - 1);
    QString out;
    out.reserve(to - from + 1);
    for (int i = from; i <= to; ++i) {
        const unsigned char b = static_cast<unsigned char>(data_.at(i));
        out.append(isPrintableAscii(b) ? QChar::fromLatin1(static_cast<char>(b)) : QLatin1Char('.'));
    }
    return out;
}

bool HexViewerWidget::parseHexQuery(const QString &query, QByteArray &bytesOut, QString *errorOut) {
    bytesOut.clear();
    QString cleaned;
    cleaned.reserve(query.size());
    const QStringList tokens = query.trimmed().split(QRegularExpression(QStringLiteral("[\\s,;:\\-]+")),
                                                     Qt::SkipEmptyParts);
    if (tokens.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("请输入要检索的十六进制字节"));
        return false;
    }
    for (QString tok : tokens) {
        if (tok.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive))
            tok = tok.mid(2);
        cleaned.append(tok);
    }
    if (cleaned.isEmpty() || (cleaned.size() % 2) != 0) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("十六进制字节序列长度需为偶数"));
        return false;
    }
    for (const QChar ch : cleaned) {
        const char c = ch.toLatin1();
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!ok) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("包含无效的十六进制字符"));
            return false;
        }
    }
    bytesOut = QByteArray::fromHex(cleaned.toLatin1());
    return !bytesOut.isEmpty();
}

bool HexViewerWidget::findPattern(const QString &query, bool hexMode, bool backward) {
    if (data_.isEmpty() || query.isEmpty()) {
        clearSearch();
        return false;
    }

    QByteArray needle;
    if (hexMode) {
        QString err;
        if (!parseHexQuery(query, needle, &err)) {
            matches_.clear();
            matchLength_ = 0;
            currentMatch_ = -1;
            if (canvas_)
                canvas_->viewport()->update();
            updateStatusLabel(err, true);
            return false;
        }
    } else {
        needle = query.toUtf8();
    }

    matches_.clear();
    matchLength_ = needle.size();
    int pos = 0;
    while (pos <= data_.size() - needle.size() && matches_.size() < kMaxSearchMatches) {
        const int found = data_.indexOf(needle, pos);
        if (found < 0)
            break;
        matches_.append(found);
        pos = found + std::max(1, int(needle.size()));
    }

    if (matches_.isEmpty()) {
        currentMatch_ = -1;
        if (canvas_)
            canvas_->viewport()->update();
        updateStatusLabel(quesail::trText(QStringLiteral("未找到匹配字节序列")), true);
        return false;
    }

    if (currentMatch_ < 0 || currentMatch_ >= matches_.size()) {
        currentMatch_ = backward ? (matches_.size() - 1) : 0;
    } else {
        currentMatch_ = backward
            ? ((currentMatch_ - 1 + matches_.size()) % matches_.size())
            : ((currentMatch_ + 1) % matches_.size());
    }

    const int targetOffset = matches_.at(currentMatch_);
    syncSelectionRange(targetOffset, targetOffset + matchLength_ - 1);
    if (canvas_) {
        canvas_->scrollToByte(targetOffset);
        canvas_->viewport()->update();
    }
    updateStatusLabel(quesail::trText(QStringLiteral("匹配 %1 / %2（偏移 0x%3）"))
                          .arg(currentMatch_ + 1)
                          .arg(matches_.size())
                          .arg(QString::number(targetOffset, 16).toUpper()));
    return true;
}

void HexViewerWidget::runSearch(bool backward) {
    const QString query = searchInput_->text();
    if (query.isEmpty()) {
        clearSearch();
        return;
    }
    const bool hexMode = searchMode_->currentData().toBool();
    findPattern(query, hexMode, backward);
}

void HexViewerWidget::clearSearch() {
    matches_.clear();
    matchLength_ = 0;
    currentMatch_ = -1;
    if (canvas_)
        canvas_->viewport()->update();
    updateStatusLabel();
}

void HexViewerWidget::copyHex() {
    const QString hex = selectedHex();
    if (hex.isEmpty())
        return;
    QApplication::clipboard()->setText(hex);
    updateStatusLabel(quesail::trText(QStringLiteral("已复制 Hex 字节")));
}

void HexViewerWidget::copyAscii() {
    const QString ascii = selectedAscii();
    if (ascii.isEmpty())
        return;
    QApplication::clipboard()->setText(ascii);
    updateStatusLabel(quesail::trText(QStringLiteral("已复制 ASCII 文本")));
}

void HexViewerWidget::refreshTheme() {
    if (canvas_)
        canvas_->refreshTheme();
}

void HexViewerWidget::syncSelectionRange(int startByte, int endByte) {
    selStart_ = startByte;
    selEnd_ = endByte;
    updateStatusLabel();
}

void HexViewerWidget::updateStatusLabel(const QString &overrideMessage, bool isError) {
    const QString summary = truncated_
        ? quesail::trText(QStringLiteral("共 %1 字节 · 预览前 %2 字节"))
              .arg(totalBytes_)
              .arg(data_.size())
        : quesail::trText(QStringLiteral("%1 字节 · %2 行"))
              .arg(totalBytes_)
              .arg(rowCount());
    summaryLabel_->setText(summary);

    copyHexBtn_->setEnabled(!data_.isEmpty());
    copyAsciiBtn_->setEnabled(!data_.isEmpty());

    statusLabel_->setProperty("sqlSeverity", isError ? QStringLiteral("error") : QString{});
    if (!overrideMessage.isEmpty()) {
        statusLabel_->setText(overrideMessage);
    } else if (selStart_ >= 0 && selStart_ < data_.size()) {
        const unsigned char b = static_cast<unsigned char>(data_.at(selStart_));
        const int selLen = std::max(1, selEnd_ - selStart_ + 1);
        statusLabel_->setText(
            quesail::trText(QStringLiteral("偏移 0x%1 (%2) · 字节 0x%3 (%4) · 已选 %5 字节"))
                .arg(QString::number(selStart_, 16).toUpper().rightJustified(kOffsetDigits, QLatin1Char('0')))
                .arg(selStart_)
                .arg(formatByteHex(b))
                .arg(int(b))
                .arg(selLen));
    } else if (truncated_) {
        statusLabel_->setText(
            quesail::trText(QStringLiteral("二进制内容超出 %1 字节预览上限，已截断显示")).arg(maxDisplayBytes_));
    } else {
        statusLabel_->setText(quesail::trText(QStringLiteral("每行 16 字节 · Offset | Hex | ASCII")));
    }
    if (statusLabel_->style()) {
        statusLabel_->style()->unpolish(statusLabel_);
        statusLabel_->style()->polish(statusLabel_);
    }
}

} // namespace quesail::ui
