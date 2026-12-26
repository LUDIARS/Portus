// Domain: service-access
#pragma once
//置いた鍵を誰が読めるかを、鍵を置く側とは別の聞き方で OS に聞く
#include <filesystem>

namespace testing {

//中に作るものを、誰でも読めるようにする既定をフォルダに付ける
void share_folder_with_everyone(const std::filesystem::path& folder);
//持ち主が今の利用者で、ほかの誰にも、どの許可も無い
bool only_me(const std::filesystem::path& file);

}
