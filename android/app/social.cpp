// Профиль: ник, фото, цвет и рамка аватарки хранятся на этом устройстве (profile.json); с аккаунтом ещё и синхронизируются.
#include <algorithm>
#include <chrono>
#include <filesystem>

#include "app.hpp"
#include "text.hpp"

namespace mx {

namespace fs = std::filesystem;

namespace {

fs::path P(const std::string& s) { return fs::u8path(s); }

long long nowMillis() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

}  // namespace

void App::socialLoad() {
    std::string text;
    Json j;
    if (readFile((P(dataDir) / "profile.json").u8string(), text) && Json::tryParse(text, j)) acct.prof = Profile::fromJson(j);
    ++acct.avatarVer;
}

void App::socialSave() {
    writeFileAtomic((P(dataDir) / "profile.json").u8string(), acct.prof.toJson().dump());
}

void App::profileChanged() {
    acct.prof.updated = nowMillis();
    socialSave();
    if (acct.loggedIn()) {  // в облако уйдёт через пару секунд тишины
        acct.profDirty = true;
        acct.profEditAt = now();
        cloudSaveState();
    }
}

void App::setAvatar(const std::string& b64) {
    acct.prof.avatar = b64;
    ++acct.avatarVer;
    profileChanged();
}

}  // namespace mx
