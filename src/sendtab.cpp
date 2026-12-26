#include "mainwindow.h"
#include "ui_mainwindow.h"
#include "addressbook.h"
#include "ui_confirm.h"
#include "ui_memodialog.h"
#include "settings.h"
#include "controller.h"
#include "featuregate.h"
#include "pqspend.h"

using json = nlohmann::json;

// A decimal comma becomes a point: dropped, it would make 15 of a typed 1,5
struct AmountValidator : public QRegularExpressionValidator {
    AmountValidator() : QRegularExpressionValidator(QRegularExpression("[0-9]{0,8}\\.?[0-9]{0,8}")) {}
    State validate(QString& input, int& pos) const override {
        input.replace(',', '.');
        return QRegularExpressionValidator::validate(input, pos);
    }
};

void MainWindow::setupSendTab() {
    // Create the validator for send to/amount fields
    amtValidator = new AmountValidator();

    ui->Amount1->setValidator(amtValidator);

    // Send button
    QObject::connect(ui->sendTransactionButton, &QPushButton::clicked, this, &MainWindow::sendButton);

    // Cancel Button
    QObject::connect(ui->cancelSendButton, &QPushButton::clicked, this, &MainWindow::cancelButton);

    // Input Combobox current text changed
    QObject::connect(ui->inputsCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
        this, &MainWindow::inputComboTextChanged);

    // Hook up add address button click
    QObject::connect(ui->addAddressButton, &QPushButton::clicked, this, &MainWindow::addAddressSection);

    // Max available Checkbox
    QObject::connect(ui->Max1, &QCheckBox::stateChanged, this, &MainWindow::maxAmountChecked);

    // The first Address button
    QObject::connect(ui->Address1, &QLineEdit::textChanged, [=, this](auto text) {
        this->addressChanged(1, text);
    });

    // The first Memo button
    QObject::connect(ui->MemoBtn1, &QPushButton::clicked, [=, this]() {
        this->memoButtonClicked(1);
    });
    setMemoEnabled(1, false);
        
    // This is the damnest thing ever. If we do AddressBook::readFromStorage() directly, the whole file
    // doesn't get read. It needs to run in a timer after everything has finished to be able to read
    // the file properly. 
    QTimer::singleShot(2000, [=, this]() { updateLabelsAutoComplete(); });

    // The first address book button
    QObject::connect(ui->AddressBook1, &QPushButton::clicked, [=, this]() {
        AddressBook::open(this, ui->Address1);
    });

    // The first Amount button
    QObject::connect(ui->Amount1, &QLineEdit::textChanged, [=, this](auto text) {
        this->amountChanged(1, text);
    });

    // Fee amount changed
    // Disable custom fees if settings say no
    ui->minerFeeAmt->setReadOnly(!Settings::getInstance()->getAllowCustomFees());
    QObject::connect(ui->minerFeeAmt, &QLineEdit::textChanged, [=, this](auto txt) {
        ui->lblMinerFeeUSD->setText(Settings::getUSDFromZecAmount(txt.toDouble()));
    });
    ui->minerFeeAmt->setText(Settings::getDecimalString(Settings::getMinerFee()));    

     // Set up focus enter to set fees
    QObject::connect(ui->tabWidget, &QTabWidget::currentChanged, [=, this](int pos) {
        if (pos == 1) {
            QString txt = ui->minerFeeAmt->text();
            ui->lblMinerFeeUSD->setText(Settings::getUSDFromZecAmount(txt.toDouble()));
        }
    });
    
    //Fees validator
    feesValidator = new AmountValidator();
    ui->minerFeeAmt->setValidator(feesValidator);

    // Font for the first Memo label
    QFont f = ui->Address1->font();
    f.setPointSize(f.pointSize() - 1);
    ui->MemoTxt1->setFont(f);

    // Set the default state for the whole page
    clearSendForm();
}

void MainWindow::updateLabelsAutoComplete() {
    QList<QString> list;
    auto labels = AddressBook::getInstance()->getAllAddressLabels();
    
    std::transform(labels.begin(), labels.end(), std::back_inserter(list), [=, this](auto la) -> QString {
        return la.first % "/" % la.second;
    });
    
    delete labelCompleter;
    labelCompleter = new QCompleter(list, this);
    labelCompleter->setCaseSensitivity(Qt::CaseInsensitive);

    // Then, find all the address fields and update the completer.
    QRegularExpression re("Address[0-9]+", QRegularExpression::CaseInsensitiveOption);
    for (auto target: ui->sendToWidgets->findChildren<QLineEdit *>(re)) {
        target->setCompleter(labelCompleter);
    }
}

void MainWindow::setDefaultPayFrom() {
    auto findMax = [=, this](QString startsWith) {
        double max_amt = 0;
        int    idx     = -1;

        for (int i=0; i < ui->inputsCombo->count(); i++) {
            auto addr = ui->inputsCombo->itemText(i);
            if (addr.startsWith(startsWith)) {
                auto amt = rpc->getModel()->getAllBalances().value(addr);
                if (max_amt < amt) {
                    max_amt = amt;
                    idx = i;
                }
            }                
        }

        return idx;
    };

    // By default, select the y-address with the most balance from the inputs combo
    auto maxZ = findMax("z");
    if (maxZ >= 0) {
        ui->inputsCombo->setCurrentIndex(maxZ);                
    } else {
        auto maxT = findMax("t");
        maxT  = maxT >= 0 ? maxT : 0;
        ui->inputsCombo->setCurrentIndex(maxT);
    }
};

void MainWindow::updateFromCombo() {
    if (!rpc)
        return;

    auto lastFromAddr = ui->inputsCombo->currentText();

    // Rebuilding the list is not a change of the from address
    const bool wasBlocked = ui->inputsCombo->blockSignals(true);
    ui->inputsCombo->clear();
    auto i = rpc->getModel()->getAllBalances().constBegin();

    // Add all the addresses into the inputs combo box
    while (i != rpc->getModel()->getAllBalances().constEnd()) {
        // Bonsai coins are shown on the Balances tab; this wallet does not spend them
        if (!Settings::isBonsaiAddress(i.key())) {
            ui->inputsCombo->addItem(i.key(), i.value());
            if (i.key() == lastFromAddr) ui->inputsCombo->setCurrentText(i.key());
        }

        ++i;
    }

    if (lastFromAddr.isEmpty()) {
        setDefaultPayFrom();
    }
    else {
        ui->inputsCombo->setCurrentText(lastFromAddr);
    }
    ui->inputsCombo->blockSignals(wasBlocked);

    // The from address is gone and the list went on to another: its whole balance was not asked for
    const QString now = ui->inputsCombo->currentText();
    if (!lastFromAddr.isEmpty() && now != lastFromAddr && ui->Max1->isChecked() && (Settings::isPQTAddress(lastFromAddr) || Settings::isPQTAddress(now))) {
        ui->Max1->setChecked(false);
        ui->Amount1->clear();
    }
    inputComboTextChanged(ui->inputsCombo->currentIndex());
}

void MainWindow::inputComboTextChanged(int index) {
    auto addr   = ui->inputsCombo->itemText(index);
    auto bal    = rpc->getModel()->getAllBalances().value(addr);
    auto balFmt = Settings::getZECDisplayFormat(bal);

    ui->sendAddressBalance->setText(balFmt);
    ui->sendAddressBalanceUSD->setText(Settings::getUSDFromZecAmount(bal));

    if (addr.isEmpty()) return;
    const bool wasPQ = Settings::isPQTAddress(sendSource), isPQ = Settings::isPQTAddress(addr);
    sendSource = addr;
    // by what the field shows: an empty list may have put the wallet's own fee there
    if (isPQ == ui->minerFeeAmt->placeholderText().isEmpty()) recalcFee();
    if ((wasPQ || isPQ) && ui->Max1->isChecked()) maxAmountChecked(Qt::Checked);
}

    
void MainWindow::addAddressSection() {
    int itemNumber = ui->sendToWidgets->children().size() - 1;

    auto verticalGroupBox = new QGroupBox(ui->sendToWidgets);
    verticalGroupBox->setTitle(QString(tr("Recipient ")) % QString::number(itemNumber));
    verticalGroupBox->setObjectName(QString("AddressGroupBox") % QString::number(itemNumber));
    auto sendAddressLayout = new QVBoxLayout(verticalGroupBox);
    sendAddressLayout->setSpacing(6);
    sendAddressLayout->setContentsMargins(11, 11, 11, 11);

    auto horizontalLayout_12 = new QHBoxLayout();
    horizontalLayout_12->setSpacing(6);
    auto label_4 = new QLabel(verticalGroupBox);
    label_4->setText(tr("Address"));
    horizontalLayout_12->addWidget(label_4);

    auto Address1 = new QLineEdit(verticalGroupBox);
    Address1->setObjectName(QString("Address") % QString::number(itemNumber)); 
    Address1->setPlaceholderText(tr("Address"));
    QObject::connect(Address1, &QLineEdit::textChanged, [=, this](auto text) {
        this->addressChanged(itemNumber, text);
    });
    Address1->setCompleter(labelCompleter);

    horizontalLayout_12->addWidget(Address1);

    auto addressBook1 = new QPushButton(verticalGroupBox);
    addressBook1->setObjectName(QStringLiteral("AddressBook") % QString::number(itemNumber));
    addressBook1->setText(tr("Address Book"));
    QObject::connect(addressBook1, &QPushButton::clicked, [=, this]() {
        AddressBook::open(this, Address1);
    });

    horizontalLayout_12->addWidget(addressBook1);

    sendAddressLayout->addLayout(horizontalLayout_12);

    auto horizontalLayout_13 = new QHBoxLayout();
    horizontalLayout_13->setSpacing(6);
        
    auto label_6 = new QLabel(verticalGroupBox);
    label_6->setText(tr("Amount"));
    horizontalLayout_13->addWidget(label_6);

    auto Amount1 = new QLineEdit(verticalGroupBox);
    Amount1->setPlaceholderText(tr("Amount"));    
    Amount1->setObjectName(QString("Amount") % QString::number(itemNumber));   
    Amount1->setBaseSize(QSize(200, 0));
    Amount1->setAlignment(Qt::AlignRight);    

    // Create the validator for send to/amount fields
    Amount1->setValidator(amtValidator);
    QObject::connect(Amount1, &QLineEdit::textChanged, [=, this](auto text) {
        this->amountChanged(itemNumber, text);
    });

    horizontalLayout_13->addWidget(Amount1);

    auto AmtUSD1 = new QLabel(verticalGroupBox);
    AmtUSD1->setObjectName(QString("AmtUSD") % QString::number(itemNumber));   
    horizontalLayout_13->addWidget(AmtUSD1);

    auto horizontalSpacer_4 = new QSpacerItem(40, 20, QSizePolicy::Expanding, QSizePolicy::Minimum);
    horizontalLayout_13->addItem(horizontalSpacer_4);

    auto MemoBtn1 = new QPushButton(verticalGroupBox);
    MemoBtn1->setObjectName(QString("MemoBtn") % QString::number(itemNumber));
    MemoBtn1->setText(tr("Memo"));    
    // Connect Memo Clicked button
    QObject::connect(MemoBtn1, &QPushButton::clicked, [=, this]() {
        this->memoButtonClicked(itemNumber);
    });
    horizontalLayout_13->addWidget(MemoBtn1);
    setMemoEnabled(itemNumber, false);

    sendAddressLayout->addLayout(horizontalLayout_13);

    auto MemoTxt1 = new QLabel(verticalGroupBox);
    MemoTxt1->setObjectName(QString("MemoTxt") % QString::number(itemNumber));
    QFont font1 = Address1->font();
    font1.setPointSize(font1.pointSize()-1);
    MemoTxt1->setFont(font1);
    MemoTxt1->setWordWrap(true);
    sendAddressLayout->addWidget(MemoTxt1);

    ui->sendToLayout->insertWidget(itemNumber-1, verticalGroupBox);

    // Set focus into the address
    Address1->setFocus();

    // Delay the call to scroll to allow the scroll window to adjust
    QTimer::singleShot(10, [=, this]() {ui->sendToScrollArea->ensureWidgetVisible(ui->addAddressButton);});                
}

void MainWindow::addressChanged(int itemNumber, const QString& text) {   
    auto addr = AddressBook::addressFromAddressLabel(text);
    setMemoEnabled(itemNumber, Settings::isZAddress(addr) || Settings::isYugenAddress(addr));
    recalcFee();
}

void MainWindow::amountChanged(int item, const QString& text) {
    auto usd = ui->sendToWidgets->findChild<QLabel*>(QString("AmtUSD") % QString::number(item));
    usd->setText(Settings::getUSDFromZecAmount(text.toDouble()));
}

void MainWindow::setMemoEnabled(int number, bool enabled) {
    auto memoBtn = ui->sendToWidgets->findChild<QPushButton*>(QString("MemoBtn") % QString::number(number));
     if (enabled) {
        memoBtn->setEnabled(true);
        memoBtn->setToolTip("");
    } else {
        memoBtn->setEnabled(false);
        memoBtn->setToolTip(tr("Only y-addresses can have memos"));
    }
}

// Whether the change of a send goes to a Sapling address. Not from a post-quantum address, whose change
// returns to it, and not once Sapling takes no more deposits.
bool MainWindow::shieldsChange(const QString& fromAddr) {
    return Settings::getInstance()->getAutoShield() && Settings::isTAddress(fromAddr) && !(rpc && rpc->isSaplingClosed());
}

// The node sets the fee from a post-quantum address, so the field then has no number
void MainWindow::showMinerFee(double fee) {
    const bool byNode = Settings::isPQTAddress(ui->inputsCombo->currentText());
    ui->minerFeeAmt->setReadOnly(byNode || !Settings::getInstance()->getAllowCustomFees());
    ui->minerFeeAmt->setPlaceholderText(byNode ? tr("Set by node") : QString());
    ui->minerFeeAmt->setText(byNode ? QString() : Settings::getDecimalString(fee));
}

void MainWindow::recalcFee()
{
    // Gather the from / to addresses
    QString fromAddr = ui->inputsCombo->currentText();
    bool sendChangeToSapling = shieldsChange(fromAddr);

    // For each addr in the sendTo tab
    int totalItems = ui->sendToWidgets->children().size() - 2;   // The last one is a spacer, so ignore that
    int totalSaplingOuts = 0;

    for (int i=0; i < totalItems; i++) {
        QString addr = ui->sendToWidgets->findChild<QLineEdit*>(QString("Address") % QString::number(i+1))->text().trimmed();
        // Remove label if it exists
        addr = AddressBook::addressFromAddressLabel(addr);

        if (Settings::getInstance()->isSaplingAddress(addr)) {
            totalSaplingOuts++;
        }
    }

    // adjust for potential change output
    if ((sendChangeToSapling || Settings::getInstance()->isSaplingAddress(fromAddr)) && !ui->Max1->isChecked()) {
       totalSaplingOuts++;
    }

    showMinerFee(Settings::getMinerFee(totalSaplingOuts));
}

void MainWindow::memoButtonClicked(int number, bool includeReplyTo) {
    // Memos can only be used with zAddrs. So check that first
    auto addr = ui->sendToWidgets->findChild<QLineEdit*>(QString("Address") + QString::number(number));
    if (! Settings::isZAddress(AddressBook::addressFromAddressLabel(addr->text()))) {
        QMessageBox msg(QMessageBox::Critical, tr("Memos can only be used with y-addresses"),
        tr("The memo field can only be used with a y-address.\n") + addr->text() + tr("\ndoesn't look like a y-address"),
        QMessageBox::Ok, this);

        msg.exec();
        return;
    }

    // Get the current memo if it exists
    auto memoTxt = ui->sendToWidgets->findChild<QLabel *>(QString("MemoTxt") + QString::number(number));
    QString currentMemo = memoTxt->text();

    Ui_MemoDialog memoDialog;
    QDialog dialog(this);
    memoDialog.setupUi(&dialog);
    Settings::saveRestore(&dialog);

    memoDialog.memoTxt->setLenDisplayLabel(memoDialog.memoSize);
    memoDialog.memoTxt->setAcceptButton(memoDialog.buttonBox->button(QDialogButtonBox::Ok));

    auto fnAddReplyTo = [=, this, &dialog]() {
        QString replyTo = ui->inputsCombo->currentText();
        if (!Settings::isZAddress(replyTo)) {
            replyTo = rpc->getDefaultSaplingAddress();
            if (replyTo.isEmpty())
                return;
        }

        memoDialog.memoTxt->includeReplyTo(replyTo);

        // MacOS has a really annoying bug where the Plaintext doesn't refresh when the content is
        // updated. So we do this ugly hack - resize the window slightly to force it to refresh
        dialog.setGeometry(dialog.geometry().adjusted(0,0,0,1));
        dialog.setGeometry(dialog.geometry().adjusted(0,0,0,-1));
    };

    // Insert From Address button
    QObject::connect(memoDialog.btnInsertFrom, &QPushButton::clicked, fnAddReplyTo);

    memoDialog.memoTxt->setPlainText(currentMemo);
    memoDialog.memoTxt->setFocus();

    if (includeReplyTo)
        fnAddReplyTo();

    if (dialog.exec() == QDialog::Accepted) {
        memoTxt->setText(memoDialog.memoTxt->toPlainText());
    }
}

void MainWindow::clearSendForm() {
    // The last one is a spacer, so ignore that
    int totalItems = ui->sendToWidgets->children().size() - 2; 

    // Clear the first recipient fields
    auto addr = ui->sendToWidgets->findChild<QLineEdit*>(QString("Address1"));
    addr->clear();
    auto amt  = ui->sendToWidgets->findChild<QLineEdit*>(QString("Amount1"));
    amt->clear();
    auto amtUSD  = ui->sendToWidgets->findChild<QLabel*>(QString("AmtUSD1"));
    amtUSD->clear();
    auto max  = ui->sendToWidgets->findChild<QCheckBox*>(QString("Max1"));
    max->setChecked(false);
    auto memo = ui->sendToWidgets->findChild<QLabel*>(QString("MemoTxt1"));
    memo->clear();

    // Disable first memo btn
    setMemoEnabled(1, false);

    // Reset the fee
    showMinerFee(Settings::getMinerFee());

    // Start the deletion after the first item, since we want to keep 1 send field there all there
    for (int i=1; i < totalItems; i++) {
        auto addressGroupBox = ui->sendToWidgets->findChild<QGroupBox*>(QString("AddressGroupBox") % QString::number(i+1));
            
        delete addressGroupBox;
    }
}

void MainWindow::maxAmountChecked(int checked) {
    if (checked == Qt::Checked) {
        ui->Amount1->setReadOnly(true);
        if (rpc == nullptr) return;

        // All its coins but the mining rewards; the node takes its fee out of them
        const QString from = ui->inputsCombo->currentText();
        if (Settings::isPQTAddress(from)) {
            recalcFee();
            ui->Amount1->setText(Settings::getDecimalString(rpc->getPQCoins().value(from).other));
            return;
        }
           
        // Calculate maximum amount
        double sumAllAmounts = 0.0;
        // Calculate all other amounts
        int totalItems = ui->sendToWidgets->children().size() - 2;   // The last one is a spacer, so ignore that        
        // Start counting the sum skipping the first one, because the MAX button is on the first one, and we don't
        // want to include it in the sum. 
        for (int i=1; i < totalItems; i++) {
            auto amt  = ui->sendToWidgets->findChild<QLineEdit*>(QString("Amount")  % QString::number(i+1));
            sumAllAmounts += amt->text().toDouble();
        }

        recalcFee();

        sumAllAmounts += ui->minerFeeAmt->text().toDouble();

        auto addr = ui->inputsCombo->currentText();

        auto maxamount  = rpc->getModel()->getAllBalances().value(addr) - sumAllAmounts;
        maxamount       = (maxamount < 0) ? 0 : maxamount;
            
        ui->Amount1->setText(Settings::getDecimalString(maxamount));
    } else if (checked == Qt::Unchecked) {
        // Just remove the readonly part, don't change the content
        ui->Amount1->setReadOnly(false);
    }
}

// Create a Tx from the current state of the send page. 
Tx MainWindow::createTxFromSendPage() {
    Tx tx;

    // Gather the from / to addresses 
    tx.fromAddr = ui->inputsCombo->currentText();
    bool sendChangeToSapling = shieldsChange(tx.fromAddr);

    // For each addr/amt in the sendTo tab
    int totalItems = ui->sendToWidgets->children().size() - 2;   // The last one is a spacer, so ignore that        
    double totalAmt = 0;
    for (int i=0; i < totalItems; i++) {
        QString addr = ui->sendToWidgets->findChild<QLineEdit*>(QString("Address") % QString::number(i+1))->text().trimmed();
        // Remove label if it exists
        addr = AddressBook::addressFromAddressLabel(addr);
        
        // If address is sprout, then we can't send change to sapling, because of turnstile.
        sendChangeToSapling = sendChangeToSapling && !Settings::getInstance()->isSproutAddress(addr);

        QString amtStr = ui->sendToWidgets->findChild<QLineEdit*>(QString("Amount")  % QString::number(i+1))->text().trimmed();
        if (amtStr.isEmpty()) {
            amtStr = "-1";; // The user didn't specify an amount
        }        

        double amt = amtStr.toDouble();
        totalAmt += amt;
        QString memo = ui->sendToWidgets->findChild<QLabel*>(QString("MemoTxt")  % QString::number(i+1))->text().trimmed();
        
        tx.toAddrs.push_back( ToFields{addr, amt, memo, memo.toUtf8().toHex()} );
    }

    tx.fee = ui->minerFeeAmt->text().toDouble();

    if (ui->Max1->isChecked() && Settings::isPQTAddress(tx.fromAddr))
        tx.call = Tx::Merge;        // askStep sets the amount and the note

    if (Settings::getInstance()->getAutoShield() && sendChangeToSapling) {
        auto saplingAddr = std::find_if(rpc->getModel()->getAllZAddresses().begin(), rpc->getModel()->getAllZAddresses().end(), [=, this](auto i) -> bool { 
            // We're finding a sapling address that is not one of the To addresses, because zcash doesn't allow duplicated addresses
            bool isSapling = Settings::getInstance()->isSaplingAddress(i); 
            if (!isSapling) return false;

            // Also check all the To addresses
            for (auto t : tx.toAddrs) {
                if (t.addr == i)
                    return false;
            }

            return true;
        });

        if (saplingAddr != rpc->getModel()->getAllZAddresses().end()) {
            double change = rpc->getModel()->getAllBalances().value(tx.fromAddr) - totalAmt - tx.fee;

            if (Settings::getDecimalString(change) != "0") {
                QString changeMemo = tr("Change from ") + tx.fromAddr;
                tx.toAddrs.push_back(ToFields{ *saplingAddr, change, changeMemo, changeMemo.toUtf8().toHex() });
            }
        }
    }
    
    return tx;
}

bool MainWindow::confirmTx(Tx tx) {

    // Function to split the address to make it easier to read. 
    // Split it into chunks of 4 chars. 
    auto fnSplitAddressForWrap = [=, this](const QString& a) -> QString {
        if (Settings::isTAddress(a))
            return a;

        QStringList ans;
        static int splitSize = 8;

        for (int i=0; i < a.length(); i+= splitSize) {
            ans << a.mid(i, splitSize);
        }

        return ans.join(" ");

        // if (! Settings::isZAddress(a)) return a;

        // auto half = a.length() / 2;
        // auto splitted = a.left(half) + "\n" + a.right(a.length() - half);
        // return splitted;
    };


    // Show a confirmation dialog
    QDialog d(this);
    Ui_confirm confirm;
    confirm.setupUi(&d);
    Settings::saveRestore(&d);

    // Remove all existing address/amt qlabels on the confirm dialog.
    int totalConfirmAddrItems = confirm.sendToAddrs->children().size();
    for (int i = 0; i < totalConfirmAddrItems / 3; i++) {
        auto addr   = confirm.sendToAddrs->findChild<QLabel*>(QString("Addr")   % QString::number(i+1));
        auto amt    = confirm.sendToAddrs->findChild<QLabel*>(QString("Amt")    % QString::number(i+1));
        auto memo   = confirm.sendToAddrs->findChild<QLabel*>(QString("Memo")   % QString::number(i+1));
        auto amtUSD = confirm.sendToAddrs->findChild<QLabel*>(QString("AmtUSD") % QString::number(i+1));
        auto spacer = confirm.sendToAddrs->findChild<QLabel*>(QString("spacer") % QString::number(i+1));

        delete memo;
        delete addr;
        delete amt;
        delete amtUSD;
        delete spacer;
    }

    // Remove the fee labels
    delete confirm.sendToAddrs->findChild<QLabel*>("labelMinerFee");
    delete confirm.sendToAddrs->findChild<QLabel*>("minerFee");
    delete confirm.sendToAddrs->findChild<QLabel*>("minerFeeUSD");
    
    auto upTo = [&](const QString& amount) { return tx.atMost && !amount.isEmpty() ? tr("up to %1").arg(amount) : amount; };

    // For each addr/amt/memo, construct the JSON and also build the confirm dialog box    
    int row = 0;
    double totalSpending = 0;

    for (int i=0; i < tx.toAddrs.size(); i++) {
        auto toAddr = tx.toAddrs[i];

        // Add new Address widgets instead of the same one.
        {
            // Address
            auto Addr = new QLabel(confirm.sendToAddrs);
            Addr->setObjectName(QString("Addr") % QString::number(i + 1));
            Addr->setWordWrap(true);
            Addr->setText(fnSplitAddressForWrap(toAddr.addr));
            confirm.gridLayout->addWidget(Addr, row, 0, 1, 1);

            // Amount (ZEC)
            auto Amt = new QLabel(confirm.sendToAddrs);
            Amt->setObjectName(QString("Amt") % QString::number(i + 1));
            Amt->setText(upTo(Settings::getZECDisplayFormat(toAddr.amount)));
            Amt->setAlignment(Qt::AlignRight | Qt::AlignTrailing | Qt::AlignVCenter);
            confirm.gridLayout->addWidget(Amt, row, 1, 1, 1);
            totalSpending += toAddr.amount;

            // Amount (USD)
            auto AmtUSD = new QLabel(confirm.sendToAddrs);
            AmtUSD->setObjectName(QString("AmtUSD") % QString::number(i + 1));
            AmtUSD->setText(upTo(Settings::getUSDFromZecAmount(toAddr.amount)));
            AmtUSD->setAlignment(Qt::AlignRight | Qt::AlignTrailing | Qt::AlignVCenter);
            confirm.gridLayout->addWidget(AmtUSD, row, 2, 1, 1);            

            // Memo
            if ((Settings::isZAddress(toAddr.addr) || Settings::isYugenAddress(toAddr.addr)) && !toAddr.txtMemo.isEmpty()) {
                row++;
                auto Memo = new QLabel(confirm.sendToAddrs);
                Memo->setObjectName(QStringLiteral("Memo") % QString::number(i + 1));
                Memo->setText(toAddr.txtMemo);
                QFont font1 = Addr->font();
                font1.setPointSize(font1.pointSize() - 1);
                Memo->setFont(font1);
                Memo->setWordWrap(true);

                confirm.gridLayout->addWidget(Memo, row, 0, 1, 3);
            }

            row ++;

            // Add an empty spacer to create a blank space
            auto spacer = new QLabel(confirm.sendToAddrs);
            spacer->setObjectName(QString("spacer") % QString::number(i + 1));
            confirm.gridLayout->addWidget(spacer, row, 0, 1, 1);

            row++;
        }
    }

    auto addNote = [&](const char* name, const QString& text) {
        auto label = new QLabel(text, confirm.sendToAddrs);
        label->setObjectName(name);
        label->setWordWrap(true);
        confirm.gridLayout->addWidget(label, row++, 0, 1, 3);
    };
    if (!tx.note.isEmpty()) addNote("coinsNote", tx.note);

    // Said once per network: auto-shield is on, but Sapling takes no more deposits
    if (Settings::getInstance()->getAutoShield() && Settings::isTAddress(tx.fromAddr) && rpc->isSaplingClosed()) {
        const QString said = "ui/saplingClosedSaid/" + rpc->getFeatureGate()->network();
        if (!QSettings().value(said, false).toBool()) {
            addNote("saplingClosedNote", tr("Sapling takes no more deposits on this network: the change stays "
                                            "transparent, and the wallet no longer offers to shield."));
            QSettings().setValue(said, true);
        }
    }

    // Add fees
    {
        auto labelMinerFee = new QLabel(confirm.sendToAddrs);
        labelMinerFee->setObjectName(QStringLiteral("labelMinerFee"));
        confirm.gridLayout->addWidget(labelMinerFee, row, 0, 1, 1);
        labelMinerFee->setText(tr("Miner Fee"));

        auto minerFee = new QLabel(confirm.sendToAddrs);
        QSizePolicy sizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        minerFee->setSizePolicy(sizePolicy);
        minerFee->setObjectName(QStringLiteral("minerFee"));
        minerFee->setAlignment(Qt::AlignRight|Qt::AlignTrailing|Qt::AlignVCenter);
        confirm.gridLayout->addWidget(minerFee, row, 1, 1, 1);
        bool feeByNode = Settings::isPQTAddress(tx.fromAddr);  // controller sends a null fee
        minerFee->setText(feeByNode ? tr("Set by node") : Settings::getZECDisplayFormat(tx.fee));
        if (!feeByNode) totalSpending += tx.fee;

        auto minerFeeUSD = new QLabel(confirm.sendToAddrs);
        QSizePolicy sizePolicy1(QSizePolicy::Minimum, QSizePolicy::Preferred);
        minerFeeUSD->setSizePolicy(sizePolicy1);
        minerFeeUSD->setObjectName(QStringLiteral("minerFeeUSD"));
        minerFeeUSD->setAlignment(Qt::AlignRight|Qt::AlignTrailing|Qt::AlignVCenter);
        confirm.gridLayout->addWidget(minerFeeUSD, row, 2, 1, 1);
        minerFeeUSD->setText(feeByNode ? QString() : Settings::getUSDFromZecAmount(tx.fee));

        if (!feeByNode && Settings::getInstance()->getAllowCustomFees() && tx.fee != Settings::getMinerFee()) {
            confirm.warningLabel->setVisible(true);            
        } else {
            // Default fee
            confirm.warningLabel->setVisible(false);
        }
    }

    // Syncing warning
    confirm.syncingWarning->setVisible(Settings::getInstance()->isSyncing());

    // No peers warning
    confirm.nopeersWarning->setVisible(Settings::getInstance()->getPeers() == 0);

    // And FromAddress in the confirm dialog 
    confirm.sendFrom->setText(fnSplitAddressForWrap(tx.fromAddr));
    if (tx.call == Tx::SendMany) {      // the others are asked with a newer balance than the model's
        QString tooltip = tr("Current balance      : ") +
            Settings::getZECUSDDisplayFormat(rpc->getModel()->getAllBalances().value(tx.fromAddr));
        tooltip += "\n" + tr("Balance after this Tx: ") +
            Settings::getZECUSDDisplayFormat(rpc->getModel()->getAllBalances().value(tx.fromAddr) - totalSpending);
        confirm.sendFrom->setToolTip(tooltip);
    }

    // Show the dialog and submit it if the user confirms
    return d.exec() == QDialog::Accepted;        
}

// Send button clicked
void MainWindow::sendButton() {
    // Create a Tx from the values on the send tab. Note that this Tx object
    // might not be valid yet.
    Tx tx = createTxFromSendPage();

    QString error = doSendTxValidations(tx);
    if (!error.isEmpty()) {
        // Something went wrong, so show an error and exit
        QMessageBox msg(QMessageBox::Critical, tr("Transaction Error"), error,
                        QMessageBox::Ok, this);

        msg.exec();

        // abort the Tx
        return;
    }

    sendSteps({ tx }, true);
}

struct MainWindow::SendRun {
    QList<Tx> steps;            // still to be done
    bool      fromSendTab;      // clear the form with the first call
    int       click;            // of sendClicks; 0 once a dialog is confirmed: then nothing replaces the run
    QString   form;             // of the Send tab when the user clicked
    bool      told = false;     // a call was made or an error shown
    int       left = 0;         // coins that did not fit into the call before, by the node's answer
};

// What a Max of the Send tab was asked with. Its amount is not in it: a refresh changes that, and to type one the user
// unticks Max.
QString MainWindow::sendFormState() {
    QStringList state{ ui->inputsCombo->currentText(), ui->Max1->isChecked() ? "Max" : "" };
    for (int i = 1; i <= ui->sendToWidgets->children().size() - 2; i++) {      // the last one is a spacer
        const QString n = QString::number(i);
        state << ui->sendToWidgets->findChild<QLineEdit*>("Address" + n)->text() << ui->sendToWidgets->findChild<QLabel*>("MemoTxt" + n)->text();
    }
    return state.join("\n");
}

// Each step is confirmed by itself, and only after the one before it is sent. A step is asked again while the
// node reports coins that did not fit into the transaction.
void MainWindow::sendSteps(const QList<Tx>& steps, bool fromSendTab) {
    askStep(std::make_shared<SendRun>(SendRun{ steps, fromSendTab, ++sendClicks, sendFormState() }));
}

// The amount of Max and Shield is read from the node before the dialog, and again after it: with another amount than
// the `confirmed` one no call is made, and the user is asked again. A confirmed step ends in a call or in a message.
void MainWindow::askStep(std::shared_ptr<SendRun> run, const QString& confirmed) {
    if (run->steps.isEmpty()) return;
    const Tx step = run->steps.first();

    if (step.call == Tx::SendMany) {
        if (!confirmTx(step)) return;
        run->steps.removeFirst();
        return callStep(run, step);
    }

    rpc->readPQCoins(step.fromAddr, [=, this](const PqSpend::Coins& coins) {
        if (run->click != 0 && run->click != sendClicks) return;

        Tx tx = step;
        tx.toAddrs[0].amount = PqSpend::amountOf(tx, coins);
        tx.atMost = PqSpend::isAtMost(tx, coins);
        tx.note = PqSpend::note(tx, coins);
        const QString amount = Settings::getDecimalString(tx.toAddrs[0].amount);
        const QString before = Settings::getZECDisplayFormat(confirmed.toDouble());
        const int     left   = std::exchange(run->left, 0);

        if (tx.toAddrs[0].amount <= 0) {
            run->steps.removeFirst();
            if (!confirmed.isEmpty()) {
                run->told = true;
                showTxFailed("", tr("The coins of this address changed, so the %1 you confirmed was not sent: nothing of it is left to send.").arg(before));
            } else if (left > 0) {
                showNotSent(tr("The node said that %1 more coins of this address are left, but it does not list them as spendable now. They were not sent.").arg(left));
            } else if (run->steps.isEmpty() && !run->told) {
                run->told = true;
                showTxFailed("", PqSpend::nothingToMove(coins));
            }
            return askStep(run);
        }
        // The height may come between two steps, or under the dialog
        if (Settings::getInstance()->isSaplingAddress(tx.toAddrs[0].addr) && rpc->isSaplingClosed()) {
            if (!confirmed.isEmpty()) ui->statusBar->clearMessage();
            return showNotSent(tr("Sapling takes no more deposits on this network, so %1 was not sent. It stays at its address.").arg(Settings::getZECDisplayFormat(tx.toAddrs[0].amount)));
        }
        if (amount == confirmed) {
            run->steps.removeFirst();
            return callStep(run, tx);
        }
        if (!confirmed.isEmpty()) {
            ui->statusBar->clearMessage();
            tx.note.prepend(tr("The coins of this address changed, so the %1 you confirmed was not sent. Confirm the new amount.").arg(before) + " ");
        }
        if (!confirmTx(tx)) return;
        run->click = 0;
        ui->statusBar->showMessage(tr("Confirmed. Reading the balance once more before the send..."));
        askStep(run, amount);
    }, [=, this](QString error) {
        if (run->click != 0 && run->click != sendClicks) return;
        showTxFailed("", tr("The balance of the address could not be read, so this step was not sent. The error was") + ":\n\n" + error);
    });
}

void MainWindow::callStep(std::shared_ptr<SendRun> run, const Tx& tx) {
    // Empty the form, unless the user has typed another send into it since
    if (run->fromSendTab && (tx.call == Tx::SendMany || run->form == sendFormState())) clearSendForm();
    run->fromSendTab = false;
    run->click = 0;
    run->told  = true;

    auto rest = std::make_shared<PqSpend::Rest>();
    rpc->executeTransaction(tx, 
        // Submitted
        [=, this](QString opid) {
            ui->statusBar->showMessage(tr("Computing Tx: ") % opid);
        },
        // Accepted
        [=, this](QString, QString txid) { 
            rpc->showSent(tx, txid, rest->moved);

            run->left = rest->coins;
            if (rest->coins > 0) run->steps.prepend(tx);
            QTimer::singleShot(0, this, [=, this]() { askStep(run); });
        },
        // Errored out: the steps after it are not asked, unless this one had only too little to pay its fee
        [=, this](QString opid, QString errStr) {
            showTxFailed(opid, errStr);
            if (PqSpend::leavesNextStep(tx, errStr)) askStep(run);
        },
        [=](const json& answer) { *rest = PqSpend::restOf(answer); }
    );
}

void MainWindow::showTxFailed(const QString& opid, const QString& error) {
    ui->statusBar->showMessage(opid.isEmpty() ? tr("The transaction failed") : tr(" Tx ") % opid % tr(" failed"), 15 * 1000);

    QMessageBox msg(QMessageBox::Critical, tr("Transaction Error"),
                    opid.isEmpty() ? error : tr("The transaction with id ") % opid % tr(" failed. The error was") + ":\n\n" + error,
                    QMessageBox::Ok, this);
    msg.setTextFormat(Qt::PlainText);       // the node's text as it is
    msg.exec();
}

// A step that was not called. What the status bar says of the one before it stays.
void MainWindow::showNotSent(const QString& text) {
    QMessageBox msg(QMessageBox::Information, tr("Not sent"), text, QMessageBox::Ok, this);
    msg.setTextFormat(Qt::PlainText);
    msg.exec();
}

QString MainWindow::doSendTxValidations(Tx tx) {
    if (!Settings::isValidAddress(tx.fromAddr)) return QString(tr("From Address is Invalid"));
    if (Settings::isBonsaiAddress(tx.fromAddr))
        return tr("Bonsai coins are shown in the wallet; this wallet does not spend them.");    

    for (auto toAddr : tx.toAddrs) {
        // An address of an upgrade that this network does not have yet, or of another network
        const QString refusal = rpc->getFeatureGate()->refusalFor(toAddr.addr);
        if (!refusal.isEmpty()) return refusal;
        if (FeatureGate::featureOf(toAddr.addr) == FeatureGate::VAULT)
            return tr("This is a YED address (Yellowback). YED is sent from the Yellowback tab.");

        if (!Settings::isValidAddress(toAddr.addr)) {
            QString addr = (toAddr.addr.length() > 100 ? toAddr.addr.left(100) + "..." : toAddr.addr);
            return QString(tr("Recipient Address ")) % addr % tr(" is Invalid");
        }

        // This technically shouldn't be possible, but issue #62 seems to have discovered a bug
        // somewhere, so just add a check to make sure. 
        if (toAddr.amount < 0) {
            return QString(tr("Amount for address '%1' is invalid!").arg(toAddr.addr));
        }
    }

    return PqSpend::refusal(tx, rpc->getPQCoins().value(tx.fromAddr), rpc->pqActions(tx.fromAddr));
}

void MainWindow::cancelButton() {
    clearSendForm();
}

