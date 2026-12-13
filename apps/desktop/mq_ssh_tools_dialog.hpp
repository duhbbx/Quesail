#pragma once

#include "quesail/mq_ssh_advanced.hpp"
#include <QDialog>

class QFrame;
class QLabel;
class QPlainTextEdit;
class QStandardItemModel;
class QTabWidget;
class QTableView;
class QTreeWidget;
class QTreeWidgetItem;
class QWidget;

namespace quesail::ui {
class Button;
class NumberInput;
class PushButton;
class Select;
class TextInput;
} // namespace quesail::ui

/// Desktop diagnostic dialog for P3-3: Protobuf wire decoding, MQ safe offset reset / DLQ
/// troubleshooting, and SSH command palette + server-to-server transfer planning.
class MqSshToolsDialog final : public QDialog {
    Q_OBJECT

public:
    explicit MqSshToolsDialog(QWidget *parent = nullptr, int initialTab = 0);

private:
    QWidget *buildProtobufTab();
    QWidget *buildMqTab();
    QWidget *buildSshTab();

    void decodeProtobufInput();
    void loadProtobufSample();
    void clearProtobufInput();
    void copyProtobufTreeText();
    void populateTreeItems(const QVector<quesail::ProtobufFieldNode> &nodes,
                           QTreeWidgetItem *parentItem);

    void generateMqCommand();
    void copyMqCommand();

    void refreshSshPaletteTable();
    void onSshPresetSelectionChanged();
    void copySelectedSshCommand();
    void generateTransferPlan();
    void copyTransferPlan();

    QTabWidget *tabs_ = nullptr;

    // Tab 1: Protobuf Wire Decoder
    quesail::ui::Select *pbEncodingSelect_ = nullptr;
    quesail::ui::Button *pbDecodeButton_ = nullptr;
    quesail::ui::Button *pbSampleButton_ = nullptr;
    quesail::ui::Button *pbClearButton_ = nullptr;
    quesail::ui::Button *pbCopyTreeButton_ = nullptr;
    QLabel *pbStatusBadge_ = nullptr;
    QPlainTextEdit *pbInputEdit_ = nullptr;
    QTreeWidget *pbTree_ = nullptr;
    QPlainTextEdit *pbFormattedEdit_ = nullptr;
    QString lastFormattedTree_;

    // Tab 2: MQ Offset Reset & DLQ Diagnostics
    quesail::ui::Select *mqBrokerSelect_ = nullptr;
    quesail::ui::TextInput *mqTopicEdit_ = nullptr;
    quesail::ui::TextInput *mqGroupEdit_ = nullptr;
    quesail::ui::TextInput *mqTargetEdit_ = nullptr;
    quesail::ui::Button *mqGenerateButton_ = nullptr;
    quesail::ui::Button *mqCopyButton_ = nullptr;
    QLabel *mqSafetyBadge_ = nullptr;
    QFrame *mqWarningCard_ = nullptr;
    QLabel *mqWarningLabel_ = nullptr;
    QPlainTextEdit *mqCommandPreview_ = nullptr;

    // Tab 3: SSH Command Palette & Server-to-Server Transfer
    quesail::ui::TextInput *sshSearchEdit_ = nullptr;
    quesail::ui::Select *sshCategorySelect_ = nullptr;
    QTableView *sshPresetsTable_ = nullptr;
    QStandardItemModel *sshPresetsModel_ = nullptr;
    quesail::ui::Button *sshCopyPresetButton_ = nullptr;
    QPlainTextEdit *sshSelectedCommandEdit_ = nullptr;
    QVector<quesail::SshCommandPreset> allPresets_;
    QVector<quesail::SshCommandPreset> filteredPresets_;

    quesail::ui::TextInput *scpSrcHostEdit_ = nullptr;
    quesail::ui::TextInput *scpSrcPathEdit_ = nullptr;
    quesail::ui::TextInput *scpDstHostEdit_ = nullptr;
    quesail::ui::TextInput *scpDstPathEdit_ = nullptr;
    quesail::ui::NumberInput *scpPortSpin_ = nullptr;
    quesail::ui::Button *scpGenerateButton_ = nullptr;
    quesail::ui::Button *scpCopyButton_ = nullptr;
    QLabel *scpStatusBadge_ = nullptr;
    QPlainTextEdit *scpPlanPreview_ = nullptr;

    quesail::ui::PushButton *closeButton_ = nullptr;
};
