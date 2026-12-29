/* MPL 2.0 - tests/storage_forms_test
 *
 * Комплексные тесты подсистемы хранилищ (IndexedDB + QuotaManager)
 * и HTML5 Forms / Constraint Validation API:
 *   1. W3C IndexedDB: тотальный порядок ключей, IDBKeyRange, autoIncrement,
 *      keyPath (включая вложенный "user.email"), вторичные unique индексы,
 *      курсоры forward/prev, ACID rollback при abort(), бинарная персистентность
 *      с проверкой контрольной суммы FNV-1a
 *   2. QuotaManager: лимиты per-origin и global, persistent protection, LRU eviction
 *   3. HTML5 Forms: Constraint Validation (required, email, url, pattern, min/max/step,
 *      minlength/maxlength), radio-группы, form.reset(), FormData (urlencoded & multipart)
 */
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

#include "dom/dom.hpp"
#include "dom/forms.hpp"
#include "dom/html_parser.hpp"
#include "storage/indexed_db.hpp"
#include "storage/quota_manager.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

#define EXPECT_TRUE(cond)                                                  \
  do {                                                                     \
    if (cond) {                                                            \
      ++gPassed;                                                           \
    } else {                                                               \
      ++gFailed;                                                           \
      std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " " #cond   \
                << "\n";                                                   \
    }                                                                      \
  } while (0)

#define EXPECT_EQ(a, b)                                                    \
  do {                                                                     \
    if ((a) == (b)) {                                                      \
      ++gPassed;                                                           \
    } else {                                                               \
      ++gFailed;                                                           \
      std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " " #a      \
                << " != " #b << " (" << (a) << " vs " << (b) << ")\n";     \
    }                                                                      \
  } while (0)

void TestIndexedDbAndPersistence() {
  using namespace storage::idb;

  // 1. Тотальный порядок ключей W3C IndexedDB: Number < Date < String < Binary < Array
  IdbKey kNum = IdbKey::Number(42);
  IdbKey kDate = IdbKey::Date(1700000000000.0);
  IdbKey kStr = IdbKey::String("alpha");
  IdbKey kBin = IdbKey::Binary({0x01, 0x02});
  IdbKey kArr = IdbKey::Array({IdbKey::Number(1), IdbKey::String("x")});
  EXPECT_TRUE(kNum < kDate);
  EXPECT_TRUE(kDate < kStr);
  EXPECT_TRUE(kStr < kBin);
  EXPECT_TRUE(kBin < kArr);

  // 2. Открытие БД и миграция схемы (VersionChange)
  IdbFactory factory;
  auto openRes = factory.open(
      "https://app.example.org", "users_db", 1,
      [](IdbTransaction& tx, uint64_t oldVer, uint64_t newVer) {
        EXPECT_EQ(oldVer, 0u);
        EXPECT_EQ(newVer, 1u);
        EXPECT_TRUE(tx.createObjectStore("users", "id", /*autoIncrement=*/true).ok());
        EXPECT_TRUE(tx.createIndex("users", "by_email", "profile.email", /*unique=*/true).ok());
        EXPECT_TRUE(tx.createIndex("users", "by_role", "role", /*unique=*/false).ok());
      });
  EXPECT_TRUE(openRes.status.ok());
  EXPECT_TRUE(openRes.database != nullptr);
  auto db = openRes.database;
  EXPECT_EQ(db->version(), 1u);
  EXPECT_TRUE(db->hasObjectStore("users"));

  // 3. Запись данных, autoIncrement, unique-индекс и откат транзакции abort()
  {
    auto tx = db->transaction({"users"}, TransactionMode::ReadWrite);
    IdbKey k1, k2, k3;
    EXPECT_TRUE(tx->add("users", R"({"id":10,"role":"admin","profile":{"email":"alice@moz.org"}})",
                        std::nullopt, &k1).ok());
    EXPECT_EQ(k1.numVal, 10.0);

    // Без поля id срабатывает autoIncrement -> 11
    EXPECT_TRUE(tx->add("users", R"({"role":"editor","profile":{"email":"bob@moz.org"}})",
                        std::nullopt, &k2).ok());
    EXPECT_EQ(k2.numVal, 11.0);

    EXPECT_TRUE(tx->add("users", R"({"id":15,"role":"admin","profile":{"email":"carol@moz.org"}})",
                        std::nullopt, &k3).ok());

    // Дублирование уникального email должно вернуть ConstraintError!
    auto dup = tx->add("users", R"({"id":20,"role":"user","profile":{"email":"alice@moz.org"}})");
    EXPECT_EQ(static_cast<int>(dup.code), static_cast<int>(IdbError::ConstraintError));

    EXPECT_TRUE(tx->commit().ok());
  }

  // Проверяем откат (abort): временная запись и удаление полностью откатываются!
  {
    auto tx = db->transaction({"users"}, TransactionMode::ReadWrite);
    EXPECT_TRUE(tx->put("users", R"({"id":99,"role":"temp","profile":{"email":"tmp@moz.org"}})").ok());
    EXPECT_TRUE(tx->remove("users", IdbKey::Number(10)).ok());
    EXPECT_EQ(tx->count("users"), size_t{3});
    tx->abort();
  }
  {
    auto ro = db->transaction({"users"}, TransactionMode::ReadOnly);
    EXPECT_EQ(ro->count("users"), size_t{3});
    EXPECT_TRUE(ro->get("users", IdbKey::Number(10)).has_value());
    EXPECT_TRUE(!ro->get("users", IdbKey::Number(99)).has_value());

    // Поиск по вторичному индексу by_email и by_role
    auto byEmail = ro->indexGet("users", "by_email", IdbKey::String("bob@moz.org"));
    EXPECT_TRUE(byEmail.has_value());
    EXPECT_EQ(byEmail->key.numVal, 11.0);

    auto admins = ro->indexGetAll("users", "by_role",
                                  KeyRange::only(IdbKey::String("admin")));
    EXPECT_EQ(admins.size(), size_t{2});

    // KeyRange bound + обратный курсор Prev
    std::vector<double> revKeys;
    ro->openCursor("users",
                   KeyRange::bound(IdbKey::Number(10), IdbKey::Number(15), false, false),
                   CursorDirection::Prev,
                   [&](const IdbRecord& rec) {
                     revKeys.push_back(rec.key.numVal);
                     return true;
                   });
    EXPECT_EQ(revKeys.size(), size_t{3});
    EXPECT_EQ(revKeys[0], 15.0);
    EXPECT_EQ(revKeys[1], 11.0);
    EXPECT_EQ(revKeys[2], 10.0);
  }

  // 4. Бинарная персистентность на диск + проверка детекции порчи (FNV-1a)
  const std::string dbPath = "/tmp/ffcpp_idb_test.bin";
  EXPECT_TRUE(db->saveToFile(dbPath));
  auto loaded = IdbDatabase::loadFromFile(dbPath);
  std::remove(dbPath.c_str());
  EXPECT_TRUE(loaded.has_value());
  EXPECT_EQ(loaded->name(), "users_db");
  EXPECT_EQ(loaded->version(), 1u);
  {
    auto ro = loaded->transaction({"users"}, TransactionMode::ReadOnly);
    EXPECT_EQ(ro->count("users"), size_t{3});
    auto found = ro->indexGet("users", "by_email", IdbKey::String("carol@moz.org"));
    EXPECT_TRUE(found.has_value());
    EXPECT_EQ(found->key.numVal, 15.0);
  }

  // Порча 1 бита в бинарном дампе должна отклоняться!
  auto rawBytes = db->serializeBinary();
  rawBytes[rawBytes.size() / 2] ^= 0xFF;
  EXPECT_TRUE(!IdbDatabase::deserializeBinary(rawBytes).has_value());
}

void TestQuotaManager() {
  using namespace storage;

  // Глобальный лимит 1000 байт, на один origin — 600 байт
  QuotaManager qm(1000, 600);
  EXPECT_TRUE(qm.updateUsage("https://a.example", StorageBucketType::IndexedDB, 400, 10));
  EXPECT_TRUE(qm.updateUsage("https://b.example", StorageBucketType::LocalStorage, 400, 20));
  qm.setPersisted("https://a.example", true);  // защищаем a.example от вытеснения

  // Превышение per-origin лимита отклоняется
  EXPECT_TRUE(!qm.updateUsage("https://c.example", StorageBucketType::IndexedDB, 700, 30));

  // Запись 400 байт в c.example требует освободить 200 байт:
  // a.example защищён (persisted), поэтому вытесняется b.example!
  EXPECT_TRUE(qm.updateUsage("https://c.example", StorageBucketType::IndexedDB, 400, 30));
  EXPECT_EQ(qm.estimate("https://a.example").usageBytes, 400u);
  EXPECT_EQ(qm.estimate("https://b.example").usageBytes, 0u);
  EXPECT_EQ(qm.estimate("https://c.example").usageBytes, 400u);
  EXPECT_EQ(qm.totalUsageBytes(), 800u);
}

void TestHtml5FormsAndValidation() {
  auto doc = dom::ParseHtmlDocument(
      "<!doctype html><html><body>"
      "<form id='reg' action='/submit' method='POST'>"
      "  <input id='em' name='email' type='email' required value='not-an-email'/>"
      "  <input id='code' name='code' type='text' pattern='[A-Z]{3}-[0-9]{2}' value='ABC-42'/>"
      "  <input id='age' name='age' type='number' min='18' max='99' step='2' value='20'/>"
      "  <input id='r1' name='plan' type='radio' value='free' checked/>"
      "  <input id='r2' name='plan' type='radio' value='pro'/>"
      "  <input id='chk' name='agree' type='checkbox' value='yes' checked/>"
      "  <input id='dis' name='ignored' type='text' value='nope' disabled/>"
      "  <select name='lang'><option value='en'>English</option><option value='ru' selected>Russian</option></select>"
      "  <textarea name='bio'>Hello World</textarea>"
      "</form>"
      "</body></html>");

  auto* form = doc->getElementById("reg");
  auto* em = doc->getElementById("em");
  auto* age = doc->getElementById("age");
  auto* r1 = doc->getElementById("r1");
  auto* r2 = doc->getElementById("r2");

  // Email невалиден -> форма невалидна
  std::vector<dom::Element*> invalid;
  EXPECT_TRUE(!dom::forms::CheckFormValidity(*form, &invalid));
  EXPECT_EQ(invalid.size(), size_t{1});
  EXPECT_TRUE(dom::forms::CheckControlValidity(*em).typeMismatch);

  // Исправляем email, но ломаем step у age (21 при min=18, step=2)
  em->inputValue = "dev@mozilla.org";
  age->inputValue = "21";
  EXPECT_TRUE(dom::forms::CheckControlValidity(*em).valid());
  EXPECT_TRUE(dom::forms::CheckControlValidity(*age).stepMismatch);

  // Исправляем age -> вся форма валидна!
  age->inputValue = "22";
  EXPECT_TRUE(dom::forms::CheckFormValidity(*form));

  // Переключение радио-группы: r2 становится checked, r1 сбрасывается!
  dom::forms::SelectRadioInGroup(*r2);
  EXPECT_TRUE(!r1->checked);
  EXPECT_TRUE(r2->checked);

  // FormData и urlencoded + multipart сериализация
  auto entries = dom::forms::ConstructFormData(*form);
  std::string urlenc = dom::forms::EncodeUrlEncoded(entries);
  EXPECT_TRUE(urlenc.find("email=dev%40mozilla.org") != std::string::npos);
  EXPECT_TRUE(urlenc.find("plan=pro") != std::string::npos);
  EXPECT_TRUE(urlenc.find("lang=ru") != std::string::npos);
  EXPECT_TRUE(urlenc.find("bio=Hello+World") != std::string::npos);
  EXPECT_TRUE(urlenc.find("ignored=") == std::string::npos);  // disabled исключён!

  auto sub = dom::forms::BuildFormSubmission(*form, "https://example.org/signup");
  EXPECT_EQ(sub.method, "POST");
  EXPECT_EQ(sub.actionUrl, "https://example.org/submit");
  EXPECT_EQ(sub.contentType, "application/x-www-form-urlencoded");

  std::string mp = dom::forms::EncodeMultipartFormData(entries, "BND123");
  EXPECT_TRUE(mp.find("--BND123\r\n") != std::string::npos);
  EXPECT_TRUE(mp.find("name=\"email\"\r\n\r\ndev@mozilla.org") != std::string::npos);
  EXPECT_TRUE(mp.find("--BND123--\r\n") != std::string::npos);

  // form.reset() возвращает исходные значения атрибутов
  dom::forms::ResetForm(*form);
  EXPECT_EQ(em->inputValue, "not-an-email");
}

}  // namespace

int main() {
  TestIndexedDbAndPersistence();
  TestQuotaManager();
  TestHtml5FormsAndValidation();

  std::cout << "[storage_forms_test] Passed: " << gPassed
            << ", Failed: " << gFailed << "\n";
  return gFailed == 0 ? 0 : 1;
}
