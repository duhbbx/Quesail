#pragma once

#include <QMessageBox>

class QDialogButtonBox;
class QLabel;
class QPlainTextEdit;
class QScrollArea;
class QVBoxLayout;

namespace quesail::ui {

class MessageDialog final : public QDialog {
    Q_OBJECT
public:
    MessageDialog(QMessageBox::Icon icon, const QString& title, const QString& text,
                  QMessageBox::StandardButtons buttons, QWidget* parent = nullptr);

    static QMessageBox::StandardButton question(QWidget*, const QString& title, const QString& text,
        QMessageBox::StandardButtons = QMessageBox::Yes | QMessageBox::No,
        QMessageBox::StandardButton defaultButton = QMessageBox::NoButton);
    static QMessageBox::StandardButton warning(QWidget*, const QString& title, const QString& text,
        QMessageBox::StandardButtons = QMessageBox::Ok,
        QMessageBox::StandardButton defaultButton = QMessageBox::NoButton);
    static QMessageBox::StandardButton information(QWidget*, const QString& title, const QString& text,
        QMessageBox::StandardButtons = QMessageBox::Ok,
        QMessageBox::StandardButton defaultButton = QMessageBox::NoButton);

    QPushButton* addButton(const QString& text, QMessageBox::ButtonRole role);
    QPushButton* addButton(QMessageBox::StandardButton button);
    QPushButton* button(QMessageBox::StandardButton button) const;
    void setDefaultButton(QMessageBox::StandardButton button);
    void setDefaultButton(QPushButton* button);
    QAbstractButton* clickedButton() const { return clickedButton_; }

    QString text() const;
    QString detailedText() const;
    void setInformativeText(const QString& text);
    void setDetailedText(const QString& text);

    void reject() override;

protected:
    void setVisible(bool visible) override;

private:
    void ensureDetailsArea();
    QString copyableText() const;
    QVBoxLayout* mainLayout_ = nullptr;
    QLabel* text_;
    QLabel* informative_;
    QScrollArea* body_;
    QWidget* detailArea_ = nullptr;
    QPlainTextEdit* details_ = nullptr;
    QWidget* footer_ = nullptr;
    QPushButton* reveal_;
    QPushButton* copyButton_ = nullptr;
    QLabel* copiedHint_ = nullptr;
    QDialogButtonBox* buttons_;
    QAbstractButton* clickedButton_ = nullptr;
    QPushButton* defaultButton_ = nullptr;
};

} // namespace quesail::ui
