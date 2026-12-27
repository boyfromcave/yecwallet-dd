#ifndef SETTINGS_H
#define SETTINGS_H

#include "precompiled.h"

struct Config {
    QString host;
    QString port;
    QString rpcuser;
    QString rpcpassword;
};

struct ToFields;
struct Tx;

struct PaymentURI {
    QString addr;
    QString amt;
    QString memo;

    // Any errors are stored here
    QString error;
};

#define DEFAULT_FEE 0.00001000

class Settings
{
public:
    static  Settings* init();
    static  Settings* getInstance();

    // AppDataLocation (wallet log, labels, sent-tx store, Yellowback subscriber conf), or
    // $HOME/.yecwallet-test-appdata under YECWALLET_TEST_ISOLATE (main.cpp): on macOS
    // AppDataLocation is the real ~/Library/Application Support whatever HOME says.
    static  QString appDataLocation();

    Config  getSettings();
    void    saveSettings(const QString& host, const QString& port, const QString& username, const QString& password);

    bool    isTestnet();
    void    setTestnet(bool isTestnet);
            
    bool    isSaplingAddress(QString addr);
    bool    isSproutAddress(QString addr);
            
    bool    isValidSaplingPrivateKey(QString pk);

    bool    isSyncing();
    void    setSyncing(bool syncing);

    int     getZcashdVersion();
    void    setZcashdVersion(int version);
    
    void    setUseEmbedded(bool r) { _useEmbedded = r; }
    bool    useEmbedded() { return _useEmbedded; }

    void    setHeadless(bool h) { _headless = h; }
    bool    isHeadless() { return _headless; }

    int     getBlockNumber();
    void    setBlockNumber(int number);
            
    bool    getSaveZtxs();
    void    setSaveZtxs(bool save);

    bool    getAutoShield();
    void    setAutoShield(bool allow);

    bool    getAllowCustomFees();
    void    setAllowCustomFees(bool allow);

    bool    getAllowFetchPrices();
    void    setAllowFetchPrices(bool allow);

    bool    getCheckForUpdates();
    void    setCheckForUpdates(bool allow);

    // Show the pages of upgrades that have no height on this network, read-only
    bool    getShowUpcoming();
    void    setShowUpcoming(bool show);

    QString get_theme_name();
    void set_theme_name(QString theme_name);

    // Yellowback (plan §4.7 Settings row). Persisted in QSettings under "yellowback/".
    bool        getYellowbackUnitCents();               // display cents instead of dollars
    void        setYellowbackUnitCents(bool cents);
    bool        getYellowbackAdvanced();                // show raw hex etc.
    void        setYellowbackAdvanced(bool advanced);
    bool        getYellowbackBackupPending();           // wallet.dat backup nag after a mint
    void        setYellowbackBackupPending(bool pending);
    // rpcversion 5: the cancel this wallet signed for a claim intent ("txid:vout" -> signed hex).
    // A second, different signed cancel of one intent is a provable equivocation (the member is
    // ejected and its bond frozen), so a signed cancel is kept and only ever re-sent.
    QString     getYellowbackSignedCancel(const QString& intentOutpoint);
    void        setYellowbackSignedCancel(const QString& intentOutpoint, const QString& hex);
    static int  getYellowbackRpcVersion();              // the newest rpcversion this build understands
    static int  getYellowbackMinRpcVersion();           // the oldest one it still accepts (beta3: 9)
    // v3: the attestation subscriber's transport (yellowback-attest subscribe), plan §4.8 Settings row.
    QString     getYellowbackTransportKind();           // "dir" | "iroh"
    void        setYellowbackTransportKind(const QString& kind);
    QString     getYellowbackTransportPath();           // dir: the shared directory
    void        setYellowbackTransportPath(const QString& path);
    QString     getYellowbackTransportRelays();         // iroh: comma-separated relay URLs
    void        setYellowbackTransportRelays(const QString& relays);
    QString     getYellowbackTransportPeers();          // iroh: comma-separated peer ids
    void        setYellowbackTransportPeers(const QString& peers);
            
    bool    isSaplingActive();

    void    setUsingZcashConf(QString confLocation);
    const   QString& getZcashdConfLocation() { return _confLocation; }

    void    setZECPrice(double p) { zecPrice = p; }
    double  getZECPrice();
    // The YEC/USD rate's provenance: the Yellowback fast median while fresh, else CoinGecko
    void    setYellowbackPrice(double p);
    void    setCoinGeckoPrice(double p);          // applied only when no fresh Yellowback price exists
    bool    yellowbackPriceFresh() const;
    QString getZECPriceSource() const { return zecPriceSource; }
    static constexpr qint64 YELLOWBACK_PRICE_FRESH_MS = 15 * 60 * 1000;

    void    setPeers(int peers);
    int     getPeers();
       
    // Static stuff
    static const QString txidStatusMessage;
    
    static void saveRestore(QDialog* d);
    static void saveRestoreTableHeader(QTableView* table, QDialog* d, QString tablename) ;

    static void openAddressInExplorer(QString address);
    static void openTxInExplorer(QString txid);

    static PaymentURI parseURI(QString paymentURI);
    static QString    paymentURIPretty(PaymentURI);

    static bool    isZAddress(QString addr);
    static bool    isTAddress(QString addr);       // not a post-quantum or Bonsai one: its fee, change and calls differ
    // A post-quantum address of plain YEC: sqf/sqs, tqf/tqs, rqf/rqs (53 characters); spent as in pqspend.h
    static bool    isPQTAddress(QString addr);
    // Bonsai (scheme 3, 6.25.0-beta7): Base58Check, 3-byte version 4ddc8c / 4f64a1 / 4c5477
    // (sqb / tqb / rqb). Display in balances and history; a payment to one is allowed only
    // when the node reports Bonsai on.
    static bool    isBonsaiAddress(QString addr);
    static bool    isYugenAddress(QString addr);   // Yugen (ruling 14): yqf/yqtf/yqrf, paid through z_sendmany
    // History and balances: the address, with " (Bonsai)" when it is one
    static QString displayAddress(QString addr);

    static QString getDecimalString(double amt);
    static QString getUSDFormat(double usdAmt);

    static QString getUSDFromZecAmount(double bal);
    static QString getZECDisplayFormat(double bal);
    static QString getZECUSDDisplayFormat(double bal);

    static QString getTokenName();
    static QString getDonationAddr();

    static double  getMinerFee(int nSaplingOutputsCount=0);
    static double  getZboardAmount();
    static QString getZboardAddr();
    
    static bool    isValidAddress(QString addr);

    static bool    addToZcashConf(QString confLocation, QString line);
    static bool    removeFromZcashConf(QString confLocation, QString option);

    static const QString labelRegExp;

    static const int     updateSpeed         = 20 * 1000;        // 20 sec
    static const int     quickUpdateSpeed    = 5  * 1000;        // 5 sec
    static const int     priceRefreshSpeed   = 60 * 60 * 1000;   // 1 hr

private:
    // This class can only be accessed through Settings::getInstance()
    Settings() = default;
    ~Settings() = default;

    static Settings* instance;

    QString _confLocation;
    QString _executable;
    bool    _isTestnet        = false;
    bool    _isSyncing        = false;
    int     _blockNumber      = 0;
    int     _zcashdVersion    = 0;
    bool    _useEmbedded      = false;
    bool    _headless         = false;
    int     _peerConnections  = 0;
    
    double  zecPrice          = 0.0;
    QString zecPriceSource    = "CoinGecko";
    qint64  yellowbackPriceAtMs = 0;
};

#endif // SETTINGS_H
