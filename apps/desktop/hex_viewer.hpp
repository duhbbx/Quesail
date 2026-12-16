#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>
#include <QWidget>

class QLabel;

namespace quesail::ui {

class Button;
class Select;
class TextInput;

/**
 * Bounded three-column binary inspector rendering `Offset | Hex Bytes | Printable ASCII`
 * with virtualized painting, byte/ASCII pattern search, selection, and copy actions.
 */
class HexViewerWidget final : public QWidget {
    Q_OBJECT

public:
    static constexpr int kDefaultMaxDisplayBytes = 1024 * 1024; // 1 MiB bounded preview
    static constexpr int kBytesPerRow = 16;

    explicit HexViewerWidget(QWidget *parent = nullptr);
    ~HexViewerWidget() override;

    void setMaxDisplayBytes(int maxBytes);
    int maxDisplayBytes() const { return maxDisplayBytes_; }

    void setData(const QByteArray &data);
    void clear();

    QByteArray displayedData() const { return data_; }
    qint64 totalByteCount() const { return totalBytes_; }
    int displayedByteCount() const { return data_.size(); }
    bool isTruncated() const { return truncated_; }
    int rowCount() const;

    QString formatRowText(int rowIndex) const;
    QString selectedHex() const;
    QString selectedAscii() const;

    bool findPattern(const QString &query, bool hexMode, bool backward = false);
    int matchCount() const { return matches_.size(); }
    int currentMatchIndex() const { return currentMatch_; }

    static bool parseHexQuery(const QString &query, QByteArray &bytesOut, QString *errorOut = nullptr);

public slots:
    void copyHex();
    void copyAscii();
    void refreshTheme();

private:
    class Canvas;

    void runSearch(bool backward);
    void clearSearch();
    void updateStatusLabel(const QString &overrideMessage = {}, bool isError = false);
    void syncSelectionRange(int startByte, int endByte);

    int maxDisplayBytes_ = kDefaultMaxDisplayBytes;
    QByteArray data_;
    qint64 totalBytes_ = 0;
    bool truncated_ = false;

    QVector<int> matches_;
    int matchLength_ = 0;
    int currentMatch_ = -1;
    int selStart_ = -1;
    int selEnd_ = -1;

    TextInput *searchInput_ = nullptr;
    Select *searchMode_ = nullptr;
    Button *prevBtn_ = nullptr;
    Button *nextBtn_ = nullptr;
    Button *clearSearchBtn_ = nullptr;
    Button *copyHexBtn_ = nullptr;
    Button *copyAsciiBtn_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    Canvas *canvas_ = nullptr;
};

} // namespace quesail::ui
