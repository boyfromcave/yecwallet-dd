#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include "precompiled.h"

#include "logger.h"

// Forward declare to break circular dependency.
class Controller;
class Settings;
class YellowbackTab;
class MultisigTab;
class QRadioButton;
class BonsaiTab;

using json = nlohmann::json;

// Struct used to hold destination info when sending a Tx. 
struct ToFields {
    QString addr;
    double  amount;
    QString txtMemo;
    QString encodedMemo;
};

// Struct used to represent a Transaction. 
struct Tx {
    // The node's call: z_sendmany, z_mergetoaddress or z_shieldcoinbase (pqspend.h)
    enum Call { SendMany, Merge, ShieldRewards };

    QString         fromAddr;
    QList<ToFields> toAddrs;
    double          fee  = 0;           // not used from a post-quantum address: the node sets it
    Call            call = SendMany;
    QString         note = {};          // what the confirm dialog says of the coins; may be empty
    bool            atMost = false;     // the amount is the most that can go: only the node knows the exact one
};

namespace Ui {
    class MainWindow;
}

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow();

    void updateLabelsAutoComplete();
    Controller* getRPC() { return rpc; }

    QCompleter*         getLabelCompleter() { return labelCompleter; }
    QRegularExpressionValidator*   getAmountValidator() { return amtValidator; }

    QString doSendTxValidations(Tx tx);
    void setDefaultPayFrom();

    void balancesReady();
    void payZcashURI(QString uri = "", QString myAddr = "");

    void validateAddress();
    void nullifierMigration();
    void rescanBlockchain();

    void updateLabels();
    void updateTAddrCombo(bool checked);
    void updatePQAddrCombo();
    void updatePQAddrType();                 // whether the Receive tab offers the post-quantum type
    void fillBalancesMenu(QMenu& menu, const QString& addr);
    void updateFromCombo();

    // Check whether the RPC is returned and payments are ready to be made
    bool isPaymentsReady() { return uiPaymentsReady; }

    Ui::MainWindow*     ui;

    QLabel*             statusLabel;
    QLabel*             statusIcon;
    QLabel*             loadingLabel;
    QWidget*            zcashdtab;
    YellowbackTab*         yellowbackTab = nullptr;    // the Yellowback tab, after Transactions
    BonsaiTab*             bonsaiTab = nullptr;        // Bonsai, only while the node reports it on
    QLabel* balYed = nullptr;                // Balance tab: the YED balance (regtest plan F-22)
    QLabel* balVaultCollateral = nullptr;    // Balance tab: YEC locked in this wallet's active vaults
    QLabel* balPqFeatures = nullptr;         // Balance tab: which pqfeatures the node has on
    QList<QWidget*> yellowbackRows;          // the widgets of those two rows
    void updateYellowbackBalanceLines();
    MultisigTab*           multisigTab = nullptr;      // shared addresses (k of n), by MultisigTab::shouldShow
    void updateMultisigShown();
    QLabel* balPq = nullptr;                 // Balance tab: post-quantum coins, Falcon multisig included
    QList<QWidget*> pqRows;
    void setPqBalanceText(const QString& text);
    void updateYellowbackShown();            // the tab and the rows, by YellowbackController::shouldShow
    void updatePqFeaturesShown();            // the features line, and the Bonsai tab by nextblock

    Logger*      logger;

    void doClose();

public slots:
    void slot_change_theme(const QString& themeName);

private:    
    void closeEvent(QCloseEvent* event);

    void setupSendTab();
    void setupTransactionsTab();
    void setupReceiveTab();
    void setupBalancesTab();
    void setupZcashdTab();
    void setupYellowbackTab();
    void setupBonsaiTab();

    void setupTurnstileDialog();
    void setupSettingsModal();
    void setupStatusBar();
    
    void clearSendForm();

    Tx   createTxFromSendPage();
    bool confirmTx(Tx tx);
    struct SendRun;                          // the calls of one send, Max or Shield (sendtab.cpp)
    void sendSteps(const QList<Tx>& steps, bool fromSendTab = false);
    void askStep(std::shared_ptr<SendRun> run, const QString& confirmed = QString());
    void callStep(std::shared_ptr<SendRun> run, const Tx& tx);
    void showTxFailed(const QString& opid, const QString& error);
    void showNotSent(const QString& text);
    QString sendFormState();
    void shieldPostQuantum(const QString& addr);
    void sendFrom(const QString& addr, const QString& to = QString(), bool sendMax = false);
    bool shieldsChange(const QString& fromAddr);
    void showMinerFee(double fee);

    void cancelButton();
    void sendButton();
    void inputComboTextChanged(int index);
    void addAddressSection();
    void maxAmountChecked(int checked);

    void editSchedule();

    void addressChanged(int number, const QString& text);
    void amountChanged (int number, const QString& text);

    void addNewZaddr(bool sapling);
    void addNewTAddr(QRadioButton* type);
    std::function<void(bool)> addZAddrsToComboList(bool sapling);

    void memoButtonClicked(int number, bool includeReplyTo = false);
    void setMemoEnabled(int number, bool enabled);
    void recalcFee();
    
    void donate();
    void addressBook();
    void importPrivKey(bool viewKey = false);
    void importFVK();
    void exportAllKeys();
    void exportAllViewKeys();
    void exportAllIVK();
    void exportKeys(QString addr = "", bool viewkey = false);
    void exportIVK(QString addr = "");
    void backupWalletDat();
    void exportTransactions();

    void doImport(QList<QString>* keys, int rescanHeight);
    void doImportFVK(QList<QString>* keys, int rescanHeight);
    void doImportWithSyncRescan(QString key, int rescanHeight, bool fvk = false);
    void rescanByRestart();

    void restoreSavedStates();
    bool eventFilter(QObject *object, QEvent *event);

    bool            uiPaymentsReady    = false;
    QString         pendingURIPayment;
    QString         sendSource;              // the from address that the Send tab was last set up for
    int             sendClicks = 0;          // a new send, Max or Shield replaces one that is not confirmed yet

    Controller*         rpc             = nullptr;
    QCompleter*         labelCompleter  = nullptr;
    QRegularExpressionValidator*   amtValidator    = nullptr;
    QRegularExpressionValidator*   feesValidator   = nullptr;

    QMovie*      loadingMovie;
};

#endif // MAINWINDOW_H
