// Domain: service-access
#include <windows.h>
//windows.h の後に置く
#include <aclapi.h>
#include <sddl.h>

#include "reading_rights.hpp"

#include <array>
#include <memory>
#include <stdexcept>
#include <string>

namespace testing {

namespace {

struct LocalDeleter {
	void operator()(void* memory) const { LocalFree(memory); }
};
using LocalPtr = std::unique_ptr<void, LocalDeleter>;

LocalPtr sid_of(const wchar_t* text) {
	PSID raw = nullptr;
	return ConvertStringSidToSidW(text, &raw) ? LocalPtr(raw) : nullptr;
}

//許可の一覧が、その相手に認めているもの。聞けなければ全部とみなす
ACCESS_MASK rights_of(PACL list, const wchar_t* account) {
	const LocalPtr sid = sid_of(account);
	TRUSTEEW trustee{};
	BuildTrusteeWithSidW(&trustee, sid.get());
	ACCESS_MASK rights = 0;
	return sid && GetEffectiveRightsFromAclW(list, &trustee, &rights) == ERROR_SUCCESS ? rights : ~ACCESS_MASK{ 0 };
}

}

void share_folder_with_everyone(const std::filesystem::path& folder) {
	PSECURITY_DESCRIPTOR raw = nullptr;
	if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;OICI;FA;;;WD)", SDDL_REVISION_1, &raw, nullptr)) {
		throw std::runtime_error("cannot make a descriptor");
	}
	const LocalPtr hold(raw);
	if (!SetFileSecurityW(folder.c_str(), DACL_SECURITY_INFORMATION, raw)) throw std::runtime_error("cannot share the folder");
}

bool only_me(const std::filesystem::path& file) {
	PSID owner = nullptr;
	PACL list = nullptr;
	PSECURITY_DESCRIPTOR raw = nullptr;
	if (GetNamedSecurityInfoW(file.c_str(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
			&owner, nullptr, &list, nullptr, &raw) != ERROR_SUCCESS || !list) return false;
	const LocalPtr hold(raw);
	std::array<wchar_t, 256> name{};
	std::array<wchar_t, 256> domain{};
	std::array<wchar_t, 256> me{};
	auto name_size = static_cast<DWORD>(name.size());
	auto domain_size = static_cast<DWORD>(domain.size());
	auto me_size = static_cast<DWORD>(me.size());
	SID_NAME_USE use{};
	if (!LookupAccountSidW(nullptr, owner, name.data(), &name_size, domain.data(), &domain_size, &use)) return false;
	if (!GetUserNameW(me.data(), &me_size) || CompareStringOrdinal(name.data(), -1, me.data(), -1, TRUE) != CSTR_EQUAL) return false;
	//誰でも、ログインした人、一般の利用者の組、管理者の組、SYSTEM
	for (const wchar_t* other : { L"S-1-1-0", L"S-1-5-11", L"S-1-5-32-545", L"S-1-5-32-544", L"S-1-5-18" }) {
		if (rights_of(list, other) != 0) return false;
	}
	return list->AceCount == 1;
}

}
