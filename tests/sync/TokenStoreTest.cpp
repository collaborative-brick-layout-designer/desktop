// Sign-ins saved before the rename (under the keychain's old service name)
// keep working: MigratingTokenStore reads through to them.

#include <gtest/gtest.h>

#include "TokenStore.h"

#include <memory>

#ifdef Q_OS_WIN
#include <QTest>
#include <qt_windows.h>
#include <wincred.h>
#endif

using namespace bld::sync;

namespace {

const QUrl kServer(QStringLiteral("https://collab.example.org"));

QString loaded(TokenStore& store) {
    QString got = QStringLiteral("(not called)");
    store.load(kServer, [&](const QString& token) { got = token; });
    return got;
}

struct Stores {
    std::shared_ptr<MemoryTokenStore> current = std::make_shared<MemoryTokenStore>();
    std::shared_ptr<MemoryTokenStore> legacy = std::make_shared<MemoryTokenStore>();
    MigratingTokenStore store{ current, legacy };
};

}  // namespace

TEST(TokenStore, KeychainServicesNameTheAppNowAndBefore) {
    EXPECT_EQ(KeychainTokenStore::kService, QStringLiteral("Collaborative Brick Layout Designer server sign-in"));
    EXPECT_EQ(KeychainTokenStore::kLegacyService, QStringLiteral("Brick Layout Designer server sign-in"));
}

TEST(TokenStore, AnOldSignInIsCopiedOverAndKept) {
    Stores s;
    s.legacy->save(kServer, QStringLiteral("bld_pat_old"));
    EXPECT_EQ(loaded(s.store), QStringLiteral("bld_pat_old"));
    EXPECT_EQ(s.current->tokens.value(TokenStore::keyFor(kServer)), QStringLiteral("bld_pat_old"));
    // An older version, after a downgrade, still finds it.
    EXPECT_EQ(s.legacy->tokens.value(TokenStore::keyFor(kServer)), QStringLiteral("bld_pat_old"));
}

TEST(TokenStore, TheNewSignInWins) {
    Stores s;
    s.legacy->save(kServer, QStringLiteral("bld_pat_old"));
    s.current->save(kServer, QStringLiteral("bld_pat_new"));
    EXPECT_EQ(loaded(s.store), QStringLiteral("bld_pat_new"));
}

TEST(TokenStore, NoSignInAnywhereIsEmpty) {
    Stores s;
    EXPECT_EQ(loaded(s.store), QString());
    EXPECT_TRUE(s.current->tokens.isEmpty());
}

TEST(TokenStore, SavingWritesTheNewServiceAndSigningOutClearsBoth) {
    Stores s;
    s.legacy->save(kServer, QStringLiteral("bld_pat_old"));
    s.store.save(kServer, QStringLiteral("bld_pat_new"));
    EXPECT_EQ(s.current->tokens.value(TokenStore::keyFor(kServer)), QStringLiteral("bld_pat_new"));
    EXPECT_EQ(s.legacy->tokens.value(TokenStore::keyFor(kServer)), QStringLiteral("bld_pat_old"));
    s.store.remove(kServer);
    EXPECT_TRUE(s.current->tokens.isEmpty());
    EXPECT_TRUE(s.legacy->tokens.isEmpty());
    EXPECT_EQ(loaded(s.store), QString());
}

#ifdef Q_OS_WIN
// Every version up to 2.1 stored a sign-in in Windows' Credential Manager under
// the server's address alone. QtKeychain 0.17 and later look for
// "<address>@<service>" unless built with USE_COMPAT_NAMING_SCHEME: an update
// without it would sign everyone out.
TEST(TokenStore, OnWindowsASignInFromAnEarlierVersionIsStillFound) {
    const QUrl server(QStringLiteral("https://token-store-test.invalid"));
    std::wstring name = TokenStore::keyFor(server).toStdWString();
    QByteArray token("bld_pat_earlier");
    CREDENTIALW cred = {};
    cred.Type = CRED_TYPE_GENERIC;
    cred.TargetName = name.data();
    cred.CredentialBlob = reinterpret_cast<LPBYTE>(token.data());
    cred.CredentialBlobSize = static_cast<DWORD>(token.size());
    cred.Persist = CRED_PERSIST_SESSION;
    ASSERT_TRUE(CredWriteW(&cred, 0)) << GetLastError();

    KeychainTokenStore store;
    QString got = QStringLiteral("(not called)");
    store.load(server, [&](const QString& found) { got = found; });
    EXPECT_TRUE(QTest::qWaitFor([&] { return got != QStringLiteral("(not called)"); }));
    EXPECT_EQ(got, QStringLiteral("bld_pat_earlier"));

    // Signing out takes that same entry away.
    store.remove(server);
    const auto gone = [&] {
        PCREDENTIALW left = nullptr;
        const bool there = CredReadW(name.c_str(), CRED_TYPE_GENERIC, 0, &left);
        if (there) CredFree(left);
        return !there;
    };
    EXPECT_TRUE(QTest::qWaitFor(gone));
    CredDeleteW(name.c_str(), CRED_TYPE_GENERIC, 0);
}
#endif
