#ifndef ADDRESSBOOK_H
#define ADDRESSBOOK_H

#include "precompiled.h"

class MainWindow;

class AddressBookModel : public QAbstractTableModel {

public:
    AddressBookModel(QTableView* parent);
    ~AddressBookModel();
                            
    void                    addNewLabel(QString label, QString addr);
    void                    removeItemAt(int row);
    QPair<QString, QString> itemAt(int row);

    int      rowCount(const QModelIndex &parent) const;
    int      columnCount(const QModelIndex &parent) const;
    QVariant data(const QModelIndex &index, int role) const;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const;

private:
    void loadData();
    void saveData();

    QTableView* parent;
    QList<QPair<QString, QString>> labels;
    QStringList headers;    
};

class FeatureGate;

class AddressBook {
public:    
    // Method that opens the AddressBook dialog window. 
    static void open(MainWindow* parent, QLineEdit* target = nullptr);

    static AddressBook* getInstance(); 
    static QString addLabelToAddress(QString addr);
    static QString addressFromAddressLabel(const QString& lblAddr);

    // What the address book holds: a Ycash address (Settings::isValidAddress), a plain-YEC post-quantum
    // address (sq.../tq.../rq..., Settings::isPQTAddress) or a Yellowback YED address (yb.../yt.../yr...,
    // 35 or 53 characters: the Yellowback tab's Receive labels). Anything else is a caller's bug.
    static bool isBookAddress(const QString& address);
    // Why a new entry is refused on the connected network, or an empty string. An address of a scheduled
    // upgrade may be saved before the height; one the network has no height for may not.
    static QString refusal(const FeatureGate& gate, const QString& address);

    // Add a new address/label to the database
    void addAddressLabel(QString label, QString address);

    // Remove a new address/label from the database
    void removeAddressLabel(QString label, QString address);

    // Update a label/address
    void updateLabel(QString oldlabel, QString address, QString newlabel);

    // Read all addresses
    const QList<QPair<QString, QString>>& getAllAddressLabels();

    // Get an address's first label
    QString getLabelForAddress(QString address);
    // Get a Label's address
    QString getAddressForLabel(QString label);
private:
    AddressBook();

    void readFromStorage();
    void writeToStorage();

    QString writeableFile();
    QList<QPair<QString, QString>> allLabels;

    static AddressBook* instance;
};

#endif // ADDRESSBOOK_H