// Copyright (c) 2026 The Ycash developers
// Distributed under the MIT software license, see the accompanying
// file LICENSE or https://www.opensource.org/licenses/mit-license.php .

#ifndef MULTISIGRPC_H
#define MULTISIGRPC_H

// The pqmultisig_* RPCs and the fields the wallet reads of them, as the workspace's
// docs/plans/yellowback-pq-multisig-spec.md 4.2 to 4.4 states them. Nothing else in the wallet
// names them. Amounts are YEC. No call returns a secret key.

namespace MultisigRpc {

// ── Methods ───────────────────────────────────────────────────────────────────────────────
constexpr const char* CREATE   = "pqmultisig_create";    // k ["sqf..", ..]
constexpr const char* NEWKEY   = "pqmultisig_newkey";
constexpr const char* GETKEY   = "pqmultisig_getkey";    // "sqf.."
constexpr const char* IMPORT   = "pqmultisig_import";    // record ( label rescan startheight keysearch )
constexpr const char* LIST     = "pqmultisig_list";
constexpr const char* NEWTX    = "pqmultisig_newtx";     // "sqk.." [{address, amount}] ( options )
constexpr const char* DECODE   = "pqmultisig_decode";    // container
constexpr const char* SIGN     = "pqmultisig_sign";      // container
constexpr const char* COMBINE  = "pqmultisig_combine";   // [container, ..]
constexpr const char* FINALIZE = "pqmultisig_finalize";  // container ( send )
constexpr const char* TIP      = "getblockcount";        // not of the contract: the node's own height

// ── Fields ────────────────────────────────────────────────────────────────────────────────
constexpr const char* ADDRESS       = "address";
constexpr const char* AMOUNT        = "amount";
constexpr const char* LABEL         = "label";
constexpr const char* K             = "k";
constexpr const char* N             = "n";
constexpr const char* KEYS          = "keys";            // the co-signers' sqf.. addresses, in policy order
constexpr const char* MYKEYS        = "mykeys";          // those of them this wallet holds
constexpr const char* BALANCE       = "balance";
constexpr const char* UNCONFIRMED   = "unconfirmed";
constexpr const char* UTXOCOUNT     = "utxocount";
constexpr const char* RECORD        = "record";
constexpr const char* CONTAINER     = "container";
constexpr const char* FEE           = "fee";
constexpr const char* INPUTS        = "inputs";
constexpr const char* OUTPUTS       = "outputs";
constexpr const char* TXID          = "txid";
constexpr const char* VOUT          = "vout";
constexpr const char* CHANGE        = "ismultisigchange";
constexpr const char* CHANGE_AMOUNT = "change";          // of pqmultisig_newtx: 0 without a change output
constexpr const char* EXPIRYHEIGHT  = "expiryheight";
constexpr const char* VERSION       = "version";
constexpr const char* NETWORK       = "network";
constexpr const char* BRANCHID      = "branchid";
constexpr const char* SIGNERS       = "signers";
constexpr const char* KEY           = "key";
constexpr const char* VALID         = "valid";
constexpr const char* HAVE          = "have";
constexpr const char* NEED          = "need";
constexpr const char* ADDED         = "added";
constexpr const char* COMPLETE      = "complete";
constexpr const char* AMOUNTS       = "amounts";
constexpr const char* AMOUNTS_CHECKED = "checked";       // value: the node found every input in its own coin set
constexpr const char* SENT          = "sent";

// pqmultisig_newtx options
constexpr const char* EXPIRYDELTA   = "expirydelta";
constexpr const char* SUBTRACTFEE   = "subtractfee";

// The account file (policy record): exactly these fields, with ADDRESS, K, N, KEYS, NETWORK, VERSION
constexpr const char* TYPE          = "type";
constexpr const char* SCHEME        = "scheme";
constexpr const char* RECORD_TYPE   = "ycash-pqmultisig";    // value

// ── Limits ────────────────────────────────────────────────────────────────────────────────
constexpr int MAX_K                 = 5;        // what the network relays
constexpr int MIN_N                 = 2;
constexpr int MAX_N                 = 16;
constexpr int EXPIRY_MIN            = 4;        // blocks
constexpr int EXPIRY_MAX            = 34560;
constexpr int EXPIRY_DEFAULT        = 1152;
constexpr int MAX_CONTAINER_TEXT    = 2796204;  // characters

// ── Error codes. The pqmultisig-* identifiers are in Multisig::explain ─────────────────────
constexpr int WARMUP_CODE           = -28;
constexpr int METHOD_NOT_FOUND_CODE = -32601;
constexpr int UNLOCK_NEEDED_CODE    = -13;
constexpr int WALLET_ERROR_CODE     = -4;
constexpr int NO_SUCH_KEY_CODE      = -5;
constexpr int INVALID_PARAMETER_CODE = -8;       // of every pqmultisig-* identifier

}

#endif // MULTISIGRPC_H
