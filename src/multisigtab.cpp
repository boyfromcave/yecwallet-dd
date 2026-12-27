// Copyright (c) 2026 The Ycash developers
// Distributed under the MIT software license, see the accompanying
// file LICENSE or https://www.opensource.org/licenses/mit-license.php .

#include "multisigtab.h"

#include "featuregate.h"
#include "multisigrpc.h"
#include "qrcodelabel.h"
#include "settings.h"

#include "ui_multisigcreate.h"
#include "ui_multisigspend.h"

#include <QSaveFile>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QTableWidget>
#include <QTabWidget>

using namespace Multisig;
namespace Rpc = MultisigRpc;

static constexpr qint64 HIGH_FEE = 5000000;     // 0.05 YEC: 100 coins of a 5-of-16 cost less
static constexpr int    MAX_SMALL_FILE = 65536; // an account file, or a list of addresses
static constexpr int    MAX_FILE_NAME = 80;     // of somebody else's file, in a message
static constexpr int    ROWS_IN_SIGHT = 40;     // recipients that the page shows without a scroll bar of their own

static QTableWidgetItem* cell(const QString& text) {
    auto* item = new QTableWidgetItem(text);
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    item->setToolTip(QString());
    return item;
}

static void setRows(QTableWidget* t, const QList<QStringList>& rows) {
    t->setRowCount(rows.size());
    for (int r = 0; r < rows.size(); ++r)
        for (int c = 0; c < rows[r].size(); ++c) t->setItem(r, c, cell(rows[r][c]));
    t->resizeColumnsToContents();
}

// As high as its rows, so that none is out of sight inside the table; a page with very many keeps a scroll bar in it
static void fitRows(QTableWidget* t) {
    int height = t->horizontalHeader()->sizeHint().height() + 2 * t->frameWidth() + t->horizontalScrollBar()->sizeHint().height();
    for (int r = 0; r < qMin(t->rowCount(), ROWS_IN_SIGHT); ++r) height += t->rowHeight(r);
    t->setMinimumHeight(qMax(120, height));
}

static json strings(const QStringList& l) {
    json a = json::array();
    for (const QString& s : l) a.push_back(s.toStdString());
    return a;
}

// pqmultisig_getkey answers with an error for a key that this wallet does not hold. The contract does not
// name that error, so the codes with which a node refuses a key or a parameter count as "not held". Every
// other one (locked, warming up, no such method, an internal error) says nothing about the key.
static bool saysNotHeld(int code) {
    return code == Rpc::WALLET_ERROR_CODE || code == Rpc::NO_SUCH_KEY_CODE || code == Rpc::INVALID_PARAMETER_CODE;
}

static QString maybeSentText() {
    return MultisigTab::tr("It is not known whether the payment was sent. Look at the balance of the shared address before you try again or make another payment.");
}

static QString accountFileName(const Record& r) { return QString("ycash-shared-address-%1-of-%2.json").arg(r.k).arg(r.n); }

// ── Construction ──────────────────────────────────────────────────────────────────────────

MultisigTab::MultisigTab(QWidget* parent) : QWidget(parent) {
    client = new Client(this);

    confirmFn = [this](const QString& title, const QString& text) {
        QMessageBox box(QMessageBox::Question, title, text, QMessageBox::Yes | QMessageBox::Cancel, this);
        box.setTextFormat(Qt::PlainText);
        box.setDefaultButton(QMessageBox::Cancel);
        return box.exec() == QMessageBox::Yes;
    };
    openFn = [this](const QString& title, const QString& filter) {
        return QFileDialog::getOpenFileNames(this, title, QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation), filter);
    };
    saveFn = [this](const QString& title, const QString& name, const QString& filter) {
        return QFileDialog::getSaveFileName(this, title,
            QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).filePath(name), filter);
    };

    auto* layout = new QVBoxLayout(this);
    banner = new QLabel(this);
    banner->setObjectName("lblBanner");
    banner->setWordWrap(true);
    layout->addWidget(banner);
    pages = new QTabWidget(this);
    layout->addWidget(pages);

    setupList();
    setupCreate();
    setupSpend();

    // Labels show text of other people (names, errors of the node): never as HTML
    for (QLabel* l : findChildren<QLabel*>()) l->setTextFormat(Qt::PlainText);
    updateAll();
}

MultisigTab::~MultisigTab() {
    delete createUi;
    delete spendUi;
}

static QScrollArea* scrolled(QWidget* page) {
    auto* area = new QScrollArea();
    area->setWidgetResizable(true);
    area->setFrameShape(QFrame::NoFrame);
    area->setWidget(page);
    return area;
}

void MultisigTab::setTransport(Client::Transport t) { client->setTransport(std::move(t)); }

void MultisigTab::setFeatureGate(FeatureGate* g) {
    if (gate != nullptr) QObject::disconnect(gate, nullptr, this, nullptr);
    gate = g;
    if (gate != nullptr) {
        QObject::connect(gate, &FeatureGate::featureStateChanged, this, [this](FeatureGate::Feature f) {
            if (f != FeatureGate::MULTISIG) return;
            updateAll();
            emit shownChanged();
        });
        QObject::connect(gate, &FeatureGate::countdownChanged, this, [this]() { updateAll(); });
    }
    updateAll();
}

// ── State ─────────────────────────────────────────────────────────────────────────────────

QString MultisigTab::network() const { return gate == nullptr ? QString() : gate->chain(); }
int     MultisigTab::tip() const     { return gate == nullptr ? -1 : gate->tipHeight(); }
bool    MultisigTab::active() const  { return gate != nullptr && gate->isActive(FeatureGate::MULTISIG); }

std::optional<bool> MultisigTab::shouldShow() const {
    if (!accountList.isEmpty()) return true;
    if (gate == nullptr) return std::nullopt;
    switch (gate->state(FeatureGate::MULTISIG)) {
        case FeatureGate::State::Scheduled:
        case FeatureGate::State::Active:  return true;
        case FeatureGate::State::Unknown: return std::nullopt;
        case FeatureGate::State::NotSet:  break;
    }
    return listOdd;
}

const Account* MultisigTab::accountOf(const QString& address) const {
    for (const Account& a : accountList)
        if (a.record.address == address) return &a;
    return nullptr;
}

void MultisigTab::onConnected() {
    accountList.clear();
    listed = listOdd = unsupported = false;
    listNetwork.clear();
    for (Flow* f : { &listFlow, &createFlow, &joinFlow, &payFlow, &reviewFlow }) restart(*f);
    if (!madeSaved) resetMade();
    joining.reset();
    ++connections;                      // another node, perhaps with another wallet: refresh() asks it for the keys again
    for (Seat& s : seats) s = Seat{ s.address, tr("not checked yet") };
    if (current) {
        current->recheck = true;
        // The answer will be dropped, and the node may have sent it
        if (current->sending) current->maybeSent = true;
        current->sending = false;
    }
    updateAll();
    emit shownChanged();
}

void MultisigTab::refresh() {
    if (!listNetwork.isEmpty() && !network().isEmpty() && listNetwork != network()) onConnected();
    updateAll();
    if (gate == nullptr || network().isEmpty() || unsupported) return;
    askHolders();
    if (current && current->recheck && current->sentTxid.isEmpty()) recheck();
    if (listFlow.busy) return;
    run(listFlow, Rpc::LIST, json::array(), [this](const json& reply) { takeList(reply); },
        [this](const QString& message, int code) {
            // What was read before stays: a coin is never hidden because of a failed call
            if (code == Rpc::METHOD_NOT_FOUND_CODE) unsupported = true;
            else say(listFlow, tr("The list could not be read again. %1").arg(explain(message, code)), true);
        });
}

void MultisigTab::run(Flow& flow, const char* method, const json& params, const std::function<void(const json&)>& ok,
                      const std::function<void(const QString&, int)>& failed, int waitMs) {
    flow.busy = true;
    const int gen = ++flow.gen;
    Flow* f = &flow;
    updateAll();
    client->call(method, params,
        [=, this](const json& reply) {
            if (f->gen != gen) return;
            f->busy = false;
            ok(reply);
            updateAll();
        },
        [=, this](const QString& message, int code) {
            if (f->gen != gen) return;
            f->busy = false;
            if (failed) failed(message, code);
            else        say(*f, explain(message, code), true);
            updateAll();
        }, waitMs);
}

void MultisigTab::restart(Flow& flow) {
    ++flow.gen;
    flow.busy = false;
    endRescan(flow);        // its answer will be dropped
    say(flow, QString());
}

void MultisigTab::endRescan(Flow& flow) {
    if (!flow.rescan) return;
    flow.rescan = false;
    emit rescanEnded();
}

void MultisigTab::say(Flow& flow, const QString& text, bool isError) {
    flow.status->setText(text);
    flow.status->setStyleSheet(isError ? "color: #c62828; font-weight: bold;" : QString());
    flow.status->setVisible(!text.isEmpty());
}

bool MultisigTab::writeFile(Flow& flow, const QString& path, const QByteArray& data) {
    QSaveFile out(path);
    bool ok = out.open(QIODevice::WriteOnly) && out.write(data) == data.size() && out.commit();
    if (ok) {
        QFile in(path);         // read it again: the coins may depend on this file
        ok = in.open(QIODevice::ReadOnly) && in.readAll() == data;
    }
    if (!ok) say(flow, tr("The file could not be saved: %1. Choose another place.").arg(QDir::toNativeSeparators(path)), true);
    return ok;
}

std::optional<QByteArray> MultisigTab::readFile(const QString& path, qint64 limit, QString* why) const {
    QFile in(path);
    if (!in.open(QIODevice::ReadOnly)) {
        *why = tr("The file could not be opened: %1").arg(oneLine(QFileInfo(path).fileName(), MAX_FILE_NAME));
        return std::nullopt;
    }
    const QByteArray data = in.read(limit + 1);
    if (data.size() > limit) {
        *why = tr("This file is too large to be the right one: %1").arg(oneLine(QFileInfo(path).fileName(), MAX_FILE_NAME));
        return std::nullopt;
    }
    return data;
}

void MultisigTab::updateAll() {
    QString text;
    if (gate == nullptr || gate->state(FeatureGate::MULTISIG) == FeatureGate::State::Unknown)
        text = tr("Waiting for the node.");
    else if (gate->state(FeatureGate::MULTISIG) == FeatureGate::State::Scheduled)
        text = tr("Shared addresses start at %1. Until then nothing can be made or signed here.").arg(gate->countdown(FeatureGate::MULTISIG));
    else if (gate->state(FeatureGate::MULTISIG) == FeatureGate::State::NotSet)
        text = tr("Shared addresses are not active on this network. Nothing can be made or signed here.");
    else if (unsupported)
        text = explain(QString(), Rpc::METHOD_NOT_FOUND_CODE);
    banner->setText(text);
    banner->setVisible(!text.isEmpty());
    showList();
    updateCreate();
    updateSpend();
}

// ── The list ──────────────────────────────────────────────────────────────────────────────

void MultisigTab::setupList() {
    auto* page = new QWidget();
    auto* layout = new QVBoxLayout(page);
    tblAccounts = new QTableWidget(0, 7, page);
    tblAccounts->setObjectName("tblAccounts");
    tblAccounts->setHorizontalHeaderLabels({ tr("Name"), tr("Signatures"), tr("Balance"), tr("Unconfirmed"), tr("Coins"), tr("Your keys"), tr("Shared address (k of n)") });
    tblAccounts->setSelectionBehavior(QAbstractItemView::SelectRows);
    tblAccounts->setSelectionMode(QAbstractItemView::SingleSelection);
    tblAccounts->setEditTriggers(QAbstractItemView::NoEditTriggers);
    layout->addWidget(tblAccounts);
    lblSum = new QLabel(page);
    lblSum->setObjectName("lblSum");
    lblSum->setWordWrap(true);
    layout->addWidget(lblSum);
    auto* row = new QHBoxLayout();
    btnCopyAccount = new QPushButton(tr("Copy the address"), page);
    btnSaveAccount = new QPushButton(tr("Save the account file..."), page);
    btnCopyAccount->setObjectName("btnCopyAccount");
    btnSaveAccount->setObjectName("btnSaveAccount");
    row->addWidget(btnCopyAccount);
    row->addWidget(btnSaveAccount);
    row->addStretch();
    layout->addLayout(row);
    listFlow.status = new QLabel(page);
    listFlow.status->setObjectName("lblListStatus");
    listFlow.status->setWordWrap(true);
    layout->addWidget(listFlow.status);
    pages->addTab(page, tr("Shared addresses"));

    QObject::connect(tblAccounts, &QTableWidget::itemSelectionChanged, this, [this]() {
        const bool one = tblAccounts->currentRow() >= 0 && tblAccounts->currentRow() < accountList.size();
        btnCopyAccount->setEnabled(one);
        btnSaveAccount->setEnabled(one);
    });
    QObject::connect(btnCopyAccount, &QPushButton::clicked, this, [this]() {
        const int r = tblAccounts->currentRow();
        if (r >= 0 && r < accountList.size()) QGuiApplication::clipboard()->setText(accountList[r].record.address);
    });
    QObject::connect(btnSaveAccount, &QPushButton::clicked, this, [this]() { saveAccountFile(); });
}

void MultisigTab::takeList(const json& reply) {
    QList<Account> next;
    bool odd = !reply.is_array();
    if (!odd)
        for (const json& row : reply) {
            const auto a = Account::fromJson(row, network());
            const bool twice = a && std::any_of(next.begin(), next.end(), [&](const Account& b) { return b.record.address == a->record.address; });
            if (a && !twice) next << *a;
            else odd = true;            // an address that is there twice would count twice
        }
    // A row that cannot be read may be one that was shown before: then every earlier row stays, unless there is a newer one
    if (odd) {
        QList<Account> merged = accountList;
        for (const Account& a : next) {
            const auto at = std::find_if(merged.begin(), merged.end(), [&](const Account& b) { return b.record.address == a.record.address; });
            if (at == merged.end()) merged << a;
            else *at = a;
        }
        next = merged;
    }
    accountList = next;
    listed      = true;
    listOdd     = odd;
    listNetwork = network();
    say(listFlow, odd ? tr("The node lists a shared address in a form that this wallet does not understand. It is not shown, or shown as it was before.") : QString(), odd);
    emit shownChanged();
}

void MultisigTab::showList() {
    const int row = tblAccounts->currentRow();
    const QString selected = row >= 0 && tblAccounts->item(row, 6) != nullptr ? tblAccounts->item(row, 6)->text() : QString();
    QList<QStringList> rows;
    qint64 sum = 0;
    int again = -1;
    for (const Account& a : accountList) {
        if (a.record.address == selected) again = rows.size();
        sum += a.balance;
        rows << QStringList{ a.label.isEmpty() ? tr("(no name)") : a.label, tr("%1 of %2").arg(a.record.k).arg(a.record.n), formatYec(a.balance),
                             formatYec(a.unconfirmed), QString::number(a.coins),
                             a.mykeys.isEmpty() ? tr("none (watch only)") : QString::number(a.mykeys.size()), a.record.address };
    }
    setRows(tblAccounts, rows);
    tblAccounts->setCurrentCell(again, 0);
    btnCopyAccount->setEnabled(again >= 0);
    btnSaveAccount->setEnabled(again >= 0);
    QString text = !listed ? tr("The shared addresses of this wallet have not been read yet.")
                 : accountList.isEmpty() ? tr("This wallet has no shared address.")
                 : tr("On shared addresses (post-quantum, Falcon keys): %1. This is not part of your spendable balance: k of the n key holders must sign to move it.").arg(formatYec(sum));
    if (!accountList.isEmpty() && gate != nullptr && gate->isSyncing()) text += " " + tr("The node is still syncing, so the balances may be incomplete.");
    lblSum->setText(text);
}

void MultisigTab::saveAccountFile() {
    const int r = tblAccounts->currentRow();
    if (r < 0 || r >= accountList.size()) return;
    const Record record = accountList[r].record;
    const QString path = saveFn(tr("Save the account file"), accountFileName(record), tr("Account file (*.json)"));
    if (!path.isEmpty() && writeFile(listFlow, path, record.toFile()))
        say(listFlow, tr("Saved. The file is not secret, but it shows who can sign together. Keep it with your recovery phrase."));
}

// ── Making a shared address ───────────────────────────────────────────────────────────────

void MultisigTab::setupCreate() {
    createUi = new Ui::MultisigCreate();
    auto* page = new QWidget();
    createUi->setupUi(page);
    createFlow.status = createUi->lblCreateStatus;
    joinFlow.status   = createUi->lblJoinStatus;
    say(createFlow, QString());
    say(joinFlow, QString());
    qr = new QRCodeLabel(createUi->grpAddress);
    qr->setFixedSize(200, 200);
    createUi->grpAddressLayout->addWidget(qr);
    pages->addTab(scrolled(page), tr("Make or load"));

    auto changed = [this]() { resetMade(); updateCreate(); };
    QObject::connect(createUi->spinN, &QSpinBox::valueChanged, this, [=, this](int n) {
        createUi->spinK->setMaximum(qMin(n, Rpc::MAX_K));
        changed();
    });
    QObject::connect(createUi->spinK, &QSpinBox::valueChanged, this, changed);
    QObject::connect(createUi->btnMyKey, &QPushButton::clicked, this, [this]() { newKey(); });
    QObject::connect(createUi->btnCopyMyKey, &QPushButton::clicked, this, [this]() { QGuiApplication::clipboard()->setText(createUi->txtMyKey->text()); });
    QObject::connect(createUi->btnAddKey, &QPushButton::clicked, this, [this]() { addKeys(createUi->txtKey->text()); });
    QObject::connect(createUi->txtKey, &QLineEdit::returnPressed, this, [this]() { addKeys(createUi->txtKey->text()); });
    QObject::connect(createUi->btnLoadKeys, &QPushButton::clicked, this, [this]() {
        const QStringList paths = openFn(tr("Load co-signer addresses"), tr("Text file (*.txt);;All files (*)"));
        for (const QString& path : paths) {
            QString why;
            const auto data = readFile(path, MAX_SMALL_FILE, &why);
            if (!data) { say(createFlow, why, true); return; }
            addKeys(QString::fromUtf8(*data));
            if (!createFlow.status->text().isEmpty()) return;
        }
    });
    QObject::connect(createUi->btnRemoveKey, &QPushButton::clicked, this, [=, this]() {
        const int r = createUi->tblKeys->currentRow();
        if (r < 0 || r >= seats.size()) return;
        seats.removeAt(r);
        say(createFlow, QString());
        changed();
    });
    QObject::connect(createUi->btnClearKeys, &QPushButton::clicked, this, [=, this]() {
        restart(createFlow);
        seats.clear();
        createUi->txtMyKey->clear();
        createUi->txtKey->clear();
        changed();
    });
    QObject::connect(createUi->btnMake, &QPushButton::clicked, this, [this]() { make(); });
    QObject::connect(createUi->btnSaveRecord, &QPushButton::clicked, this, [this]() { saveRecord(); });
    QObject::connect(createUi->btnCopyAddress, &QPushButton::clicked, this, [this]() { QGuiApplication::clipboard()->setText(createUi->txtAddress->text()); });
    QObject::connect(createUi->btnLoadRecord, &QPushButton::clicked, this, [this]() { loadRecord(); });
    QObject::connect(createUi->btnJoin, &QPushButton::clicked, this, [this]() { join(); });
}

void MultisigTab::resetMade() {
    made.reset();
    madeSaved = false;
}

static QString lossText(int k, int n) {
    if (n == k)
        return MultisigTab::tr("Every co-signer has to sign. If one key is lost, the coins are lost for ever: nobody can recover them.");
    return MultisigTab::tr("Up to %1 of the %2 keys may be lost. If more are lost, the coins are lost for ever: nobody can recover them. "
                           "So replace a lost key at once: move the coins to a new shared address.").arg(n - k).arg(n);
}

void MultisigTab::updateCreate() {
    const auto& u = *createUi;
    const bool ready = active() && !unsupported && !createFlow.busy;
    const int n = u.spinN->value(), k = u.spinK->value();
    const bool full = seats.size() >= n, saved = made && madeSaved;
    u.lblLoss->setText(lossText(k, n));
    for (QWidget* w : { static_cast<QWidget*>(u.spinN), static_cast<QWidget*>(u.spinK) }) w->setEnabled(ready && !saved);
    u.btnMyKey->setEnabled(ready && !full && !saved && u.txtMyKey->text().isEmpty());
    u.btnCopyMyKey->setEnabled(!u.txtMyKey->text().isEmpty());
    for (QWidget* w : { static_cast<QWidget*>(u.txtKey), static_cast<QWidget*>(u.btnAddKey), static_cast<QWidget*>(u.btnLoadKeys) }) w->setEnabled(ready && !full);
    QList<QStringList> rows;
    for (const Seat& s : seats) rows << QStringList{ s.address, s.holder };
    const int row = u.tblKeys->currentRow();
    setRows(u.tblKeys, rows);
    if (row >= 0 && row < rows.size()) u.tblKeys->setCurrentCell(row, 0);
    u.btnRemoveKey->setEnabled(ready && !seats.isEmpty() && !saved);
    u.btnClearKeys->setEnabled(!seats.isEmpty() || createFlow.busy);
    u.btnMake->setEnabled(ready && seats.size() == n && !made);

    u.grpSave->setVisible(made && !madeSaved);
    u.btnSaveRecord->setEnabled(ready);
    u.lblSaveLoss->setText(lossText(k, n));
    u.grpAddress->setVisible(saved);
    u.txtAddress->setText(saved ? made->address : QString());
    if (saved) qr->setQrcodeString(made->address);

    const bool joinReady = active() && !unsupported && !joinFlow.busy;
    u.btnLoadRecord->setEnabled(joinReady);
    rows.clear();
    if (joining)
        for (const QString& key : joining->keys)
            rows << QStringList{ key, !joinAsked ? tr("not checked yet") : joinMine.contains(key) ? tr("this wallet") : tr("another co-signer") };
    setRows(u.tblJoin, rows);
    u.boxJoin->setVisible(joining.has_value());
    u.btnJoin->setEnabled(joinReady && joining && joinAsked);
    u.btnJoin->setText(joinAsked && joinMine.isEmpty() ? tr("Add as watch only") : tr("Add to this wallet"));
    if (joining) {
        QString text = tr("Shared address (%1 of %2): %3").arg(joining->k).arg(joining->n).arg(joining->address);
        if (accountOf(joining->address) != nullptr) text += "\n" + tr("This wallet already has it.");
        if (joinAsked && joinMine.isEmpty())
            text += "\n" + tr("None of its keys was found in this wallet. As watch only you see its balance and cannot sign. If you restored this wallet from its "
                              "recovery phrase, unlock it first: adding the file then also looks for your key.");
        u.lblJoin->setText(text);
    }
}

void MultisigTab::newKey() {
    say(createFlow, QString());
    run(createFlow, Rpc::NEWKEY, json::array(), [this](const json& reply) {
        const QString key = textField(reply, Rpc::ADDRESS);
        QStringList present;
        for (const Seat& s : seats) present << s.address;
        const QString why = refuseCosigner(key, network(), present);
        if (!why.isEmpty()) { say(createFlow, tr("The node's new key cannot be used. %1").arg(why), true); return; }
        createUi->txtMyKey->setText(key);
        seats << Seat{ key, tr("this wallet"), true };
        resetMade();
    });
}

void MultisigTab::addKeys(const QString& text) {
    static const QRegularExpression between("[\\s,;]+");
    say(createFlow, QString());
    if (text.contains('{')) {
        say(createFlow, tr("This looks like an account file. Use \"Load an account file\" below."), true);
        return;
    }
    const QStringList list = text.split(between, Qt::SkipEmptyParts);
    if (list.isEmpty()) say(createFlow, tr("There is no address in it."), true);
    for (const QString& key : list) {
        if (seats.size() >= createUi->spinN->value()) {
            say(createFlow, tr("The list already has all %1 co-signers.").arg(createUi->spinN->value()), true);
            break;
        }
        QStringList present;
        for (const Seat& s : seats) present << s.address;
        const QString why = refuseCosigner(key, network(), present);
        if (!why.isEmpty()) { say(createFlow, oneLine(key, 80) + "\n" + why, true); break; }
        seats << Seat{ key, tr("not checked yet") };
        createUi->txtKey->clear();
        resetMade();
    }
    askHolders();
    updateCreate();
}

void MultisigTab::askHolders() {
    QStringList keys;
    for (Seat& s : seats) {
        if (s.asked) continue;
        s.asked = true;
        keys << s.address;
    }
    const int connection = connections;
    auto set = [=, this](const QString& address, const QString& holder) {
        if (connection != connections) return;
        for (Seat& s : seats)
            if (s.address == address) s.holder = holder;
        updateCreate();
    };
    for (const QString& key : keys)
        client->call(Rpc::GETKEY, json::array({ key.toStdString() }),
            [=](const json& reply) { set(key, textField(reply, Rpc::ADDRESS) == key ? tr("this wallet") : tr("not known")); },
            [=, this](const QString&, int code) {
                // The wallet of a new connection may not hold the key that the one before made
                if (saysNotHeld(code) && connection == connections && createUi->txtMyKey->text() == key) createUi->txtMyKey->clear();
                set(key, saysNotHeld(code) ? tr("another co-signer") : tr("not known"));
            });
}

void MultisigTab::make() {
    if (!active() || createFlow.busy || seats.size() != createUi->spinN->value()) return;
    QStringList keys;
    for (const Seat& s : seats) keys << s.address;
    const int k = createUi->spinK->value();
    say(createFlow, QString());
    run(createFlow, Rpc::CREATE, json::array({ k, strings(keys) }), [=, this](const json& reply) {
        // The wallet computes the address too: the node's answer has to be the same
        QString why;
        const auto r = Record::fromJson(field(reply, Rpc::RECORD), network(), &why);
        if (!r || r->k != k || r->keys != policyOrder(keys) || textField(reply, Rpc::ADDRESS) != r->address) {
            say(createFlow, tr("The node's answer does not fit what you entered. No address was made. %1").arg(why), true);
            return;
        }
        made = r;
        madeSaved = false;
    });
}

void MultisigTab::saveRecord() {
    if (!made || madeSaved || createFlow.busy) return;
    const Record r = *made;
    const int gen = createFlow.gen;
    const QString path = saveFn(tr("Save the account file"), accountFileName(r), tr("Account file (*.json)"));
    if (gen != createFlow.gen || !made || made->address != r.address) {
        say(createFlow, tr("The connection or the address changed while the dialog was open. Nothing was saved."), true);
        return;
    }
    if (path.isEmpty()) {
        say(createFlow, tr("The account file is not saved yet. The address is shown once it is."));
        return;
    }
    if (!writeFile(createFlow, path, r.toFile())) return;
    say(createFlow, QString());
    importRecord(createFlow, r, createUi->txtLabel->text().trimmed(), false, 0, [=, this](const QStringList& mykeys) {
        madeSaved = true;
        if (mykeys.isEmpty())
            say(createFlow, tr("Saved. None of the keys was found in this wallet: you can watch this address, and cannot sign for it."), true);
        else
            say(createFlow, tr("Saved. Keep the file with your recovery phrase, and see that every co-signer has a copy."));
    });
}

void MultisigTab::importRecord(Flow& flow, const Record& r, const QString& label, bool rescan, int height,
                               const std::function<void(const QStringList&)>& ok) {
    json params = json::array({ r.toJson(), label.toStdString(), rescan });
    if (rescan) params.push_back(height);
    Flow* f = &flow;
    run(flow, Rpc::IMPORT, params, [=, this](const json& reply) {
        endRescan(*f);
        QStringList mykeys;
        int k = 0, n = 0;
        bool fits = textField(reply, Rpc::ADDRESS) == r.address && read(reply, Rpc::K, &k) && k == r.k && read(reply, Rpc::N, &n) && n == r.n &&
                    field(reply, Rpc::MYKEYS).is_array();
        if (fits)
            for (const json& key : field(reply, Rpc::MYKEYS)) {
                const QString s = key.is_string() ? QString::fromStdString(key.get<std::string>()) : QString();
                fits = fits && r.keys.contains(s);
                mykeys << s;
            }
        if (!fits) { say(*f, tr("The node's answer does not fit the account file. Check the list of shared addresses."), true); return; }
        ok(mykeys);
        QTimer::singleShot(0, this, [this]() { refresh(); });
    }, [=, this](const QString& message, int code) {
        endRescan(*f);
        say(*f, tr("The address was not added to this wallet. %1").arg(explain(message, code)), true);
    }, rescan ? 0 : 120000);
    // After the call is on its way: from here the wallet's other calls are held back
    if (rescan && flow.busy) {
        flow.rescan = true;
        emit rescanStarted(tr("Adding the shared address and searching the chain from height %1.").arg(height));
    }
}

// ── Joining: an account file ──────────────────────────────────────────────────────────────

void MultisigTab::loadRecord() {
    const QStringList paths = openFn(tr("Load an account file"), tr("Account file (*.json);;All files (*)"));
    if (paths.isEmpty()) return;
    restart(joinFlow);
    joining.reset();
    joinMine.clear();
    joinAsked = false;
    QString why;
    const auto data = readFile(paths.first(), MAX_SMALL_FILE, &why);
    if (data) joining = Record::fromFile(*data, network(), &why);
    if (!joining) say(joinFlow, why, true);
    else askJoinHolder(0);
    updateCreate();
}

void MultisigTab::askJoinHolder(int index) {
    if (index >= joining->keys.size()) { joinAsked = true; return; }
    const QString key = joining->keys[index];
    run(joinFlow, Rpc::GETKEY, json::array({ key.toStdString() }),
        [=, this](const json& reply) {
            if (textField(reply, Rpc::ADDRESS) != key) {
                say(joinFlow, tr("The node did not answer whether this wallet holds %1. Load the file again.").arg(key), true);
                return;
            }
            joinMine << key;
            askJoinHolder(index + 1);
        },
        [=, this](const QString& message, int code) {
            if (saysNotHeld(code)) askJoinHolder(index + 1);
            else say(joinFlow, explain(message, code), true);
        });
}

void MultisigTab::join() {
    if (!joining || !joinAsked || joinFlow.busy) return;
    say(joinFlow, QString());
    importRecord(joinFlow, *joining, createUi->txtJoinLabel->text().trimmed(), createUi->chkRescan->isChecked(), createUi->spinRescan->value(),
        [this](const QStringList& mykeys) {
            say(joinFlow, mykeys.isEmpty() ? tr("Added as watch only: none of its keys was found in this wallet, so it cannot sign. If you restored this wallet from its recovery "
                                                                "phrase, unlock it and add the file again: that also looks for your key.")
                                           : tr("Added. This wallet can sign for it."));
            joining.reset();
            createUi->chkRescan->setChecked(false);
            createUi->txtJoinLabel->clear();
        });
}

// ── A new payment ─────────────────────────────────────────────────────────────────────────

void MultisigTab::setupSpend() {
    spendUi = new Ui::MultisigSpend();
    auto* page = new QWidget();
    spendUi->setupUi(page);
    payFlow.status    = spendUi->lblPayStatus;
    reviewFlow.status = spendUi->lblReviewStatus;
    say(payFlow, QString());
    say(reviewFlow, QString());
    // The amounts stand before the long texts, so a narrow window never hides them
    spendUi->tblOutputs->horizontalHeader()->moveSection(2, 1);
    spendUi->tblInputs->horizontalHeader()->moveSection(1, 0);
    spendUi->tblPay->setRowCount(1);
    spendUi->tblPay->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    pages->addTab(scrolled(page), tr("Pay and sign"));

    QObject::connect(spendUi->cmbAccount, &QComboBox::currentIndexChanged, this, [this]() {
        payFrom = spendUi->cmbAccount->currentData().toString();
        updateSpend();
    });
    QObject::connect(spendUi->spinExpiry, &QSpinBox::valueChanged, this, [this]() { updateSpend(); });
    QObject::connect(spendUi->btnAddRow, &QPushButton::clicked, this, [this]() { spendUi->tblPay->insertRow(spendUi->tblPay->rowCount()); });
    QObject::connect(spendUi->btnRemoveRow, &QPushButton::clicked, this, [this]() {
        auto* t = spendUi->tblPay;
        t->removeRow(t->currentRow() >= 0 ? t->currentRow() : t->rowCount() - 1);
        if (t->rowCount() == 0) t->setRowCount(1);
    });
    QObject::connect(spendUi->btnNewPayment, &QPushButton::clicked, this, [this]() { newPayment(); });
    QObject::connect(spendUi->btnOpen, &QPushButton::clicked, this, [this]() {
        const QStringList paths = openFn(tr("Open payment files"), tr("Payment file (*.ypmt);;All files (*)"));
        QList<File> files;
        say(reviewFlow, QString());
        for (const QString& path : paths) {
            QString why;
            const auto data = readFile(path, Rpc::MAX_CONTAINER_TEXT + 2, &why);     // a line end may follow
            if (!data) { say(reviewFlow, why, true); return; }
            files << File{ oneLine(QFileInfo(path).fileName(), MAX_FILE_NAME), QString::fromLatin1(*data).trimmed() };
        }
        openFiles(files);
    });
    QObject::connect(spendUi->btnPaste, &QPushButton::clicked, this, [this]() {
        const QString text = QGuiApplication::clipboard()->text().trimmed();
        say(reviewFlow, QString());
        if (text.isEmpty() || text.size() > Rpc::MAX_CONTAINER_TEXT) { say(reviewFlow, tr("There is no payment in the clipboard."), true); return; }
        openFiles({ File{ tr("The pasted text"), text } });
    });
    QObject::connect(spendUi->btnClose, &QPushButton::clicked, this, [this]() { closePayment(); });
    QObject::connect(spendUi->btnSign, &QPushButton::clicked, this, [this]() { sign(); });
    QObject::connect(spendUi->btnSend, &QPushButton::clicked, this, [this]() { send(); });
    QObject::connect(spendUi->btnSaveTx, &QPushButton::clicked, this, [this]() { savePayment(); });
    QObject::connect(spendUi->btnRecheck, &QPushButton::clicked, this, [this]() { recheck(); });
    QObject::connect(spendUi->btnCopyTx, &QPushButton::clicked, this, [this]() {
        if (!current) return;
        QGuiApplication::clipboard()->setText(current->container);
        say(reviewFlow, tr("Copied. Give the text to the next co-signer, and save the file too: the clipboard is soon overwritten."));
    });
}

void MultisigTab::updateSpend() {
    const auto& u = *spendUi;
    // The account list. The choice is kept apart from it, by its address, also while the account is not in the list.
    {
        const QSignalBlocker quiet(u.cmbAccount);
        u.cmbAccount->clear();
        for (const Account& a : accountList)
            u.cmbAccount->addItem(tr("%1 (%2 of %3)").arg(a.label.isEmpty() ? a.record.address.left(12) + "..." : a.label, QString::number(a.record.k), QString::number(a.record.n)), a.record.address);
        if (payFrom.isEmpty()) payFrom = u.cmbAccount->currentData().toString();    // the first one, until the user chooses
        u.cmbAccount->setCurrentIndex(u.cmbAccount->findData(payFrom));             // -1, never another address than the one chosen
    }
    const Account* from = accountOf(u.cmbAccount->currentData().toString());
    u.lblFrom->setText(from ? from->record.address : tr("-"));
    u.lblFromBalance->setText(from ? formatYec(from->balance) : tr("-"));
    u.lblExpiryTime->setText(tr("%1. All needed co-signers have to sign and the payment has to be sent within this time.").arg(blocksText(u.spinExpiry->value())));
    u.btnNewPayment->setEnabled(active() && !unsupported && !payFlow.busy && !reviewFlow.busy && from != nullptr && !current);
    u.btnNewPayment->setToolTip(current ? tr("Close the open payment first.") : QString());
    showReview();
}

void MultisigTab::newPayment() {
    const Account* from = accountOf(spendUi->cmbAccount->currentData().toString());
    if (from == nullptr || !active() || payFlow.busy || reviewFlow.busy || current) return;
    const QString address = from->record.address;
    auto refuse = [this](const QString& text) { say(payFlow, text, true); };
    say(payFlow, QString());

    struct Payee { QString address; qint64 amount; };
    QList<Payee> payees;
    qint64 sum = 0;
    auto* t = spendUi->tblPay;
    t->setCurrentItem(nullptr);         // takes over a cell that is being edited
    for (int r = 0; r < t->rowCount(); ++r) {
        auto textOf = [&](int c) { return t->item(r, c) == nullptr ? QString() : t->item(r, c)->text().trimmed(); };
        const QString to = textOf(0), amountText = textOf(1);
        if (to.isEmpty() && amountText.isEmpty()) continue;
        const auto amount = parseAmount(amountText);
        if (!amount) return refuse(tr("Line %1: \"%2\" is not an amount. Use a point and at most 8 decimals, for example 1.25.").arg(r + 1).arg(amountText.left(40)));
        const Address a = decodeAddress(to);
        const auto feature = FeatureGate::featureOf(to);
        if (feature == FeatureGate::VAULT)
            return refuse(tr("Line %1: this is a YED address. A shared address holds and pays YEC only.").arg(r + 1));
        if (Settings::isZAddress(to) || feature == FeatureGate::YUGEN)
            return refuse(tr("Line %1: a shared address cannot pay a shielded address. Pay a transparent or post-quantum address.").arg(r + 1));
        if (a.kind == Address::Invalid)
            return refuse(tr("Line %1: this address has a typing mistake (its checksum is wrong), or is not an address.").arg(r + 1));
        const QString refused = gate->refusalFor(to);
        if (!refused.isEmpty()) return refuse(tr("Line %1: %2").arg(r + 1).arg(refused));
        for (const Payee& p : payees)
            if (p.address == to) return refuse(tr("Line %1: this recipient is there twice. Put the amounts together.").arg(r + 1));
        payees << Payee{ to, *amount };
        sum += *amount;
    }
    if (payees.isEmpty()) return refuse(tr("Enter a recipient and an amount."));
    if (sum > from->balance) return refuse(tr("The shared address has only %1 confirmed.").arg(formatYec(from->balance)));
    const bool subtract = spendUi->chkSubtractFee->isChecked();
    if (subtract && payees.size() != 1) return refuse(tr("The fee can be taken from the amount only with one recipient."));

    json to = json::array();
    for (const Payee& p : payees) to.push_back(json{ {Rpc::ADDRESS, p.address.toStdString()}, {Rpc::AMOUNT, plainYec(p.amount).toStdString()} });
    json options = { {Rpc::EXPIRYDELTA, spendUi->spinExpiry->value()} };
    if (subtract) options[Rpc::SUBTRACTFEE] = true;
    const int delta = spendUi->spinExpiry->value();

    run(payFlow, Rpc::NEWTX, json::array({ address.toStdString(), to, options }), [=, this](const json& reply) {
        const QString container = textField(reply, Rpc::CONTAINER);
        run(payFlow, Rpc::DECODE, json::array({ container.toStdString() }), [=, this](const json& decoded) {
            QString why;
            const auto d = describe(decoded, &why);
            if (!d) { say(payFlow, why, true); return; }
            // It has to be the payment that was asked for: the recipients, and nothing besides them but change
            QList<Description::Output> rest = d->outputs;
            bool fits = d->address == address && d->signers.isEmpty();
            for (const Payee& p : payees) {
                const qint64 amount = subtract ? p.amount - d->fee : p.amount;
                auto is = [&](const auto& o) { return o.address == p.address && o.amount == amount; };
                // Paid to the shared address itself, the change can have the same amount: the marked one is left for it
                auto at = std::find_if(rest.begin(), rest.end(), [&](const auto& o) { return is(o) && !o.change; });
                if (at == rest.end()) at = std::find_if(rest.begin(), rest.end(), is);
                fits = fits && at != rest.end();
                if (at != rest.end()) rest.erase(at);
            }
            fits = fits && (rest.isEmpty() || (rest.size() == 1 && rest.first().change));
            if (!fits) { say(payFlow, tr("The node made another payment than the one you entered. It was discarded, and nothing is signed."), true); return; }
            if (!d->fitsNewTx(reply, rest.isEmpty() ? 0 : rest.first().amount)) {
                say(payFlow, tr("The node says two different things about the fee, the change, the coins or the expiry of this payment. It was discarded, and nothing is signed."), true);
                return;
            }
            // Specification 4.3: never without an expiry, and at most at tip + 1 + expirydelta
            const QString wrongExpiry = tr("The node made a payment that expires at another time than you asked for (%1). It was discarded, and nothing is signed.").arg(d->expiryText(tip()));
            if (d->expiryheight == 0 || d->expired(tip())) { say(payFlow, wrongExpiry, true); return; }
            auto accept = [=, this]() {
                take(container, *d, true);
                say(payFlow, tr("The payment is ready below. Check it, sign it if you are a co-signer, save it and give the file to the others."));
                say(reviewFlow, QString());
                spendUi->tblPay->setRowCount(0);
                spendUi->tblPay->setRowCount(1);
            };
            const int limit = d->expiryheight - 1 - delta;       // the lowest tip that allows this height
            if (tip() >= limit) { accept(); return; }
            // Later than asked, or the node has a block that this wallet has not heard of yet
            run(payFlow, Rpc::TIP, json::array(), [=, this](const json& height) {
                if (height.is_number_integer() && height.get<qint64>() >= limit) accept();
                else say(payFlow, wrongExpiry, true);
            }, [=, this](const QString&, int) { say(payFlow, wrongExpiry, true); });
        });
    });
}

// ── Opening and combining payment files ───────────────────────────────────────────────────

std::optional<Description> MultisigTab::describe(const json& reply, QString* why) const {
    auto d = Description::fromJson(reply, network(), why);
    if (!d) return d;
    if (const Account* a = accountOf(d->address)) {
        *why = d->refuseFor(*a);
        if (!why->isEmpty()) return std::nullopt;
    }
    return d;
}

void MultisigTab::take(const QString& container, const Description& d, bool unsaved) {
    // With a payment open, it is the same one with more signatures
    const bool maybeSent = current && current->maybeSent;
    current = Current{ container, d, unsaved };
    current->maybeSent = maybeSent;
}

void MultisigTab::openFiles(QList<File> files) {
    if (files.isEmpty()) return;
    if (reviewFlow.busy || payFlow.busy) {      // a refresh began to check the open payment while the dialog was open
        say(reviewFlow, tr("The node was still checking a payment, so nothing was opened. Open the files again."), true);
        return;
    }
    const File first = files.takeFirst();
    addFile(first, [=, this]() { openFiles(files); });
}

void MultisigTab::addFile(const File& file, const std::function<void()>& next) {
    // Below what an earlier file of the same choice got
    auto refuse = [=, this](const QString& text) {
        const QString before = reviewFlow.status->text();
        say(reviewFlow, (before.isEmpty() ? QString() : before + "\n") + tr("%1 was not taken. %2").arg(file.name, text), true);
    };
    run(reviewFlow, Rpc::DECODE, json::array({ file.text.toStdString() }), [=, this](const json& reply) {
        QString why;
        const auto d = describe(reply, &why);
        if (!d) return refuse(why);
        // The node puts no file with an invalid signature together with another one, but sends one that has enough valid ones
        const QString bad = d->invalidSigners().join(", ");
        if (!current && !bad.isEmpty() && !d->complete) {
            refuse(tr("The signature of %1 in it is not valid. That co-signer has to sign again.").arg(bad));
            next();
            return;
        }
        if (!current) {
            take(file.text, *d, false);
            next();
            return;
        }
        if (!current->sentTxid.isEmpty()) return refuse(tr("The open payment is already sent. Close it first."));
        const QString other = current->d.difference(*d);
        if (!other.isEmpty()) return refuse(tr("It does not belong to the open payment: %1.").arg(other));
        if (!bad.isEmpty()) {
            refuse(tr("The signature of %1 in it is not valid. That co-signer has to sign again.").arg(bad));
            next();
            return;
        }
        if (!current->d.invalidSigners().isEmpty())
            return refuse(tr("The fault is in the open payment, not in this file: the signature of %1 in it is not valid. Close it, and open the other files without it.")
                              .arg(current->d.invalidSigners().join(", ")));
        const QStringList have = current->d.signedBy();
        QSet<QString> all(have.begin(), have.end());
        const QStringList more = d->signedBy();
        all.unite(QSet<QString>(more.begin(), more.end()));
        if (more.isEmpty()) return refuse(tr("Nobody has signed it, so it adds nothing."));
        if (all.size() == have.size())
            return refuse(tr("It holds only signatures that are already there (%1). The same co-signer counts once: another one has to sign.").arg(more.join(", ")));

        run(reviewFlow, Rpc::COMBINE, json::array({ json::array({ current->container.toStdString(), file.text.toStdString() }) }), [=, this](const json& combined) {
            const QString container = textField(combined, Rpc::CONTAINER);
            run(reviewFlow, Rpc::DECODE, json::array({ container.toStdString() }), [=, this](const json& result) {
                QString why;
                const auto both = describe(result, &why);
                if (!both) return refuse(why);
                const QStringList now = both->signedBy();
                if (!current->d.difference(*both).isEmpty() || QSet<QString>(now.begin(), now.end()) != all)
                    return refuse(tr("The node put the files together in a way that does not fit them. The open payment is unchanged."));
                take(container, *both, true);
                next();
            }, [=, this](const QString& m, int c) { refuse(explain(m, c)); });
        }, [=, this](const QString& m, int c) { refuse(explain(m, c)); });
    }, [=, this](const QString& m, int c) { refuse(explain(m, c)); });
}

void MultisigTab::closePayment() {
    if (current && current->sending) return;        // the answer is waited for: it says whether the payment is sent
    const bool open = current && current->sentTxid.isEmpty(), maybeSent = open && current->maybeSent;
    QStringList ask;
    if (maybeSent) ask << maybeSentText();
    if (open && current->unsaved) ask << tr("The payment file with the newest signatures is not saved.");
    if (!ask.isEmpty() && !confirmFn(tr("Close this payment"), ask.join("\n\n") + "\n\n" + tr("Close it anyway?"))) return;
    restart(reviewFlow);
    current.reset();
    say(payFlow, maybeSent ? maybeSentText() : QString(), maybeSent);
    updateSpend();
}

void MultisigTab::savePayment() {
    if (!current) return;
    const QString name = QString("ycash-payment-%1-of-%2-signed.ypmt").arg(current->d.have).arg(current->d.n);
    const QString container = current->container;
    const bool complete = current->d.complete;
    const QString path = saveFn(tr("Save the payment file"), name, tr("Payment file (*.ypmt)"));
    if (path.isEmpty() || !writeFile(reviewFlow, path, container.toLatin1())) return;
    // The dialog lets answers of the node in: the payment may be closed by now, or another one
    if (!current || current->container != container) {
        say(reviewFlow, tr("Saved the payment as it was when you pressed the button. It changed while the dialog was open."));
        return;
    }
    current->unsaved = false;
    say(reviewFlow, complete ? tr("Saved.") : tr("Saved. Give the file to the next co-signer."));
}

void MultisigTab::recheck() {
    if (!current || reviewFlow.busy) return;
    say(reviewFlow, QString());
    current->recheck = true;            // until an answer fits
    run(reviewFlow, Rpc::DECODE, json::array({ current->container.toStdString() }), [this](const json& reply) {
        QString why;
        const auto d = describe(reply, &why);
        if (d) why = current->d.difference(*d);
        if (!why.isEmpty()) {
            // It may hold signatures that are nowhere else: it stays, to be saved, and cannot be signed or sent
            say(reviewFlow, tr("The node now describes this payment in another way, so it cannot be signed or sent: %1").arg(why), true);
            return;
        }
        current->d = *d;
        current->recheck = false;
    });
}

// ── The review ────────────────────────────────────────────────────────────────────────────

QString MultisigTab::signRefusal() const {
    if (!current) return tr("No payment is open.");
    const Description& d = current->d;
    if (!current->sentTxid.isEmpty()) return tr("This payment is sent.");
    if (!active()) return tr("Shared addresses are not active on this network.");
    if (current->recheck) return tr("The connection to the node is new, or the node described this payment in another way. Press \"Check again\".");
    if (d.expired(tip())) return tr("This payment has expired. Make a new one.");
    if (!d.amountsChecked())
        return tr("The node could not find the coins of this payment in its own copy of the chain, so the amounts and the fee shown may be false. "
                  "You cannot sign it now. Wait until the node has all blocks, then press \"Check again\".");
    const Account* a = accountOf(d.address);
    if (a == nullptr) return tr("This wallet does not know the shared address. Load its account file first (\"Make or load\").");
    const QString other = d.refuseFor(*a);      // the account may have been added after the file was opened
    if (!other.isEmpty()) return other;
    if (a->mykeys.isEmpty()) return tr("This wallet holds no key of this shared address, so it cannot sign.");
    const QStringList done = d.signedBy();
    for (const QString& key : a->mykeys)
        if (!done.contains(key)) return QString();
    return tr("This wallet has signed.");
}

QString MultisigTab::sendRefusal() const {
    if (!current) return tr("No payment is open.");
    const Description& d = current->d;
    if (!current->sentTxid.isEmpty()) return tr("This payment is sent.");
    if (!active()) return tr("Shared addresses are not active on this network.");
    if (current->recheck) return tr("The connection to the node is new, or the node described this payment in another way. Press \"Check again\".");
    if (d.expired(tip())) return tr("This payment has expired and cannot be sent. Make a new one.");
    if (const Account* a = accountOf(d.address)) {
        const QString other = d.refuseFor(*a);
        if (!other.isEmpty()) return other;
    }
    if (!d.complete) return tr("%1 more signatures are needed before it can be sent. Open the files of the other co-signers.").arg(d.need - d.have);
    if (!d.amountsChecked()) return tr("The node could not check the amounts of this payment. Wait until it has all blocks, then press \"Check again\".");
    return QString();
}

void MultisigTab::showReview() {
    const auto& u = *spendUi;
    const bool idle = !reviewFlow.busy && !payFlow.busy;
    u.lblNothing->setVisible(!current);
    u.boxReview->setVisible(current.has_value());
    u.btnOpen->setEnabled(idle && !network().isEmpty() && !unsupported);
    u.btnPaste->setEnabled(u.btnOpen->isEnabled());
    u.btnClose->setEnabled(current && !current->sending);
    const QString noSign = signRefusal(), noSend = sendRefusal();
    u.btnSign->setEnabled(idle && noSign.isEmpty());
    u.btnSend->setEnabled(idle && noSend.isEmpty());
    for (QPushButton* b : { u.btnSaveTx, u.btnCopyTx, u.btnRecheck }) b->setEnabled(idle && current);
    if (!current) {
        // Nothing of an earlier payment stays behind
        for (QTableWidget* t : { u.tblOutputs, u.tblInputs, u.tblSigners }) t->setRowCount(0);
        fitRows(u.tblOutputs);
        for (QLabel* l : { u.lblSource, u.lblTotal, u.lblFee, u.lblExpiry, u.lblAmounts, u.lblProgress, u.lblSignHint, u.lblSendHint }) l->clear();
        return;
    }

    const Description& d = current->d;
    const Account* a = accountOf(d.address);
    qint64 paid = 0;
    int recipients = 0;
    QList<QStringList> rows;
    for (const auto& o : d.outputs) {
        if (!o.change) { paid += o.amount; ++recipients; }
        rows << QStringList{ o.change ? tr("Change") : tr("Recipient"), o.address, formatYec(o.amount) };
    }
    setRows(u.tblOutputs, rows);
    fitRows(u.tblOutputs);
    u.lblOutputs->setText(tr("Recipients. Change goes back to the shared address.") +
                          (rows.size() > ROWS_IN_SIGHT ? " " + tr("There are %1 lines: scroll in the table to see every one.").arg(rows.size()) : QString()));
    rows.clear();
    for (const auto& i : d.inputs) rows << QStringList{ i.txid + ":" + QString::number(i.vout), formatYec(i.amount) };
    setRows(u.tblInputs, rows);

    u.lblSource->setText(tr("%1 (%2 of %3)").arg(d.address).arg(d.k).arg(d.n) + (a != nullptr && !a->label.isEmpty() ? "\n" + a->label : QString()));
    u.lblTotal->setText(tr("%1 to %2 recipient(s), and the fee").arg(formatYec(paid)).arg(recipients));
    u.lblFee->setText(formatYec(d.fee) + (d.fee > HIGH_FEE ? "\n" + tr("WARNING: this fee is unusually high.") : QString()));
    u.lblExpiry->setText(d.expiryText(tip()) + (d.expiresTooLate(tip()) ? "\n" + tr("WARNING: this is no usual time. Whoever holds the signatures can send the payment until then, also when you no longer expect it.") : QString()));
    u.lblAmounts->setText(d.amountsChecked() ? tr("checked: the node found every coin in its own copy of the chain")
                                             : tr("NOT CHECKED: the amounts and the fee may be false"));
    u.lblAmounts->setStyleSheet(d.amountsChecked() ? QString() : "color: #c62828; font-weight: bold;");

    rows.clear();
    QStringList keys = a != nullptr ? a->record.keys : QStringList();
    if (a == nullptr)
        for (const auto& s : d.signers) keys << s.key;
    const QStringList good = d.signedBy(), bad = d.invalidSigners();
    for (const QString& key : keys)
        rows << QStringList{ key + (a != nullptr && a->mykeys.contains(key) ? " " + tr("(this wallet)") : QString()),
                             good.contains(key) ? tr("signed") : bad.contains(key) ? tr("NOT VALID, has to sign again") : tr("not signed") };
    setRows(u.tblSigners, rows);
    u.lblProgress->setText(tr("%1 of %2 signed (%3 needed)").arg(d.have).arg(d.n).arg(d.need));
    u.lblSignHint->setText(noSign.isEmpty() ? tr("Sign only if you know every recipient and amount above.") : noSign);
    const bool maybeSent = current->maybeSent && current->sentTxid.isEmpty();
    u.lblSendHint->setText(!current->sentTxid.isEmpty() ? tr("This payment is sent. Transaction: %1").arg(current->sentTxid)
                           : (maybeSent ? maybeSentText() + "\n" : QString()) +
                             (current->sending ? tr("The payment is being sent. Wait for the answer of the node.")
                              : noSend.isEmpty() ? tr("There are enough signatures. One co-signer sends the payment.") : noSend));
    u.lblSendHint->setStyleSheet(maybeSent ? "color: #c62828; font-weight: bold;" : QString());
}

// ── Sign and send ─────────────────────────────────────────────────────────────────────────

void MultisigTab::sign() {
    if (reviewFlow.busy || payFlow.busy) return;
    const QString no = signRefusal();
    if (!no.isEmpty()) { say(reviewFlow, no, true); return; }
    say(reviewFlow, QString());
    const QStringList own = accountOf(current->d.address)->mykeys;      // there is one: signRefusal() is empty
    run(reviewFlow, Rpc::SIGN, json::array({ current->container.toStdString() }), [=, this](const json& reply) {
        const QString container = textField(reply, Rpc::CONTAINER);
        int added = -1;
        read(reply, Rpc::ADDED, &added);
        run(reviewFlow, Rpc::DECODE, json::array({ container.toStdString() }), [=, this](const json& decoded) {
            QString why;
            const auto d = describe(decoded, &why);
            if (d) why = current->d.difference(*d);
            const QStringList before = current->d.signedBy(), after = d ? d->signedBy() : QStringList();
            bool fits = why.isEmpty() && added >= 0 && after.size() == before.size() + added;
            for (const QString& key : before) fits = fits && after.contains(key);
            for (const QString& key : after) fits = fits && (before.contains(key) || own.contains(key));    // new: only by keys of this wallet
            if (!fits) {
                say(reviewFlow, tr("The signed file does not fit the payment you checked. It was discarded: do not go on with this payment. %1").arg(why), true);
                return;
            }
            take(container, *d, current->unsaved || added > 0);
            say(reviewFlow, added == 0 ? tr("The node added no signature of this wallet. Nothing was added.")
                          : d->complete ? tr("Signed. There are enough signatures: the payment can be sent.")
                          : tr("Signed. Save the payment file and give it to the next co-signer."));
        });
    });
}

void MultisigTab::send() {
    if (reviewFlow.busy || payFlow.busy) return;
    const QString no = sendRefusal();
    if (!no.isEmpty()) { say(reviewFlow, no, true); return; }
    QStringList lines;
    for (const auto& o : current->d.outputs)
        if (!o.change) lines << tr("%1 to %2").arg(formatYec(o.amount), o.address);
    if (lines.isEmpty()) lines << tr("Everything goes back to the shared address.");
    const int shown = 12;
    if (lines.size() > shown) {
        const int more = lines.size() - shown;
        lines = lines.mid(0, shown);
        lines << tr("and %1 more, listed on the page").arg(more);
    }
    const int gen = reviewFlow.gen;
    if (!confirmFn(tr("Send the payment"), tr("This cannot be undone.") + "\n\n" + lines.join("\n") + "\n\n" + tr("Fee: %1").arg(formatYec(current->d.fee)))) return;
    if (gen != reviewFlow.gen || !sendRefusal().isEmpty()) {
        say(reviewFlow, tr("The connection or the payment changed while the question was open. Nothing was sent now."), true);
        return;
    }
    say(reviewFlow, QString());
    // From here to the answer nothing closes or replaces the payment, except a new connection: see onConnected()
    current->sending = true;
    run(reviewFlow, Rpc::FINALIZE, json::array({ current->container.toStdString(), true }), [this](const json& reply) {
        current->sending = false;
        static const QRegularExpression hash("^[0-9a-f]{64}\\z");
        const QString txid = textField(reply, Rpc::TXID);
        const bool sent = field(reply, Rpc::SENT) == json(true);
        if (!sent || !hash.match(txid).hasMatch()) {
            current->maybeSent = true;
            say(reviewFlow, tr("The node did not confirm that it sent the payment. Look at the balance of the shared address before you try again."), true);
            return;
        }
        current->sentTxid = txid;
        current->unsaved  = false;
        say(reviewFlow, tr("Sent. Transaction: %1").arg(txid));
        QTimer::singleShot(0, this, [this]() { refresh(); });
    }, [this](const QString& message, int code) {
        current->sending = false;
        if (code == 0) current->maybeSent = true;
        // A refusal is about this try only: it does not tell what became of an earlier one
        say(reviewFlow, explain(message, code) + (current->maybeSent ? " " + maybeSentText() : QString()), true);
    });
}
