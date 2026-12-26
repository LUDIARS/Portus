// Domain: service-access
//許可は今の利用者の 1 行だけ。フォルダの許可は引き継がない。POSIX は private_file_posix.cpp
#include <windows.h>
//windows.h の後に置く
#include <aclapi.h>
#include <sddl.h>

#include "private_file.hpp"

#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

namespace service_key {

namespace {

struct LocalDeleter {
	void operator()(void* memory) const { LocalFree(memory); }
};
struct HandleDeleter {
	void operator()(void* handle) const { CloseHandle(handle); }
};
using LocalPtr = std::unique_ptr<void, LocalDeleter>;
using HandlePtr = std::unique_ptr<void, HandleDeleter>;

Problem failed(const char* what) {
	return std::string(what) + " (Windows のエラー " + std::to_string(GetLastError()) + ")";
}

//今の利用者の SID
class Account {
public:
	Account() {
		HANDLE raw = nullptr;
		if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return;
		const HandlePtr token(raw);
		DWORD size = 0;
		GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size);
		if (size < sizeof(TOKEN_USER)) return;
		buffer_.resize(size);
		if (!GetTokenInformation(token.get(), TokenUser, buffer_.data(), size, &size)) return;
		CopyMemory(&user_, buffer_.data(), sizeof(user_));
	}

	PSID sid() const { return user_.User.Sid; }
	std::optional<std::wstring> text() const {
		LPWSTR raw = nullptr;
		if (!sid() || !ConvertSidToStringSidW(sid(), &raw)) return std::nullopt;
		const LocalPtr hold(raw);
		return std::wstring(raw);
	}

private:
	std::vector<std::byte> buffer_;	//user_ の SID はこの中を指す
	TOKEN_USER user_{};
};

//持ち主も今の利用者にする。管理者として動くと、既定の持ち主は管理者の組になる
LocalPtr owner_only_descriptor(const Account& account) {
	const auto sid = account.text();
	if (!sid) return nullptr;
	const std::wstring text = L"O:" + *sid + L"D:P(A;;FA;;;" + *sid + L")";
	PSECURITY_DESCRIPTOR raw = nullptr;
	if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(text.c_str(), SDDL_REVISION_1, &raw, nullptr)) return nullptr;
	return LocalPtr(raw);
}

//作ったファイル。仕上がらなければ消す
class NewFile {
public:
	NewFile(const std::filesystem::path& path, void* descriptor) {
		SECURITY_ATTRIBUTES security{ sizeof(SECURITY_ATTRIBUTES), descriptor, FALSE };
		//リンクをたどらない。許可は作るときに渡し、ほかの利用者が開ける瞬間を作らない
		HANDLE raw = CreateFileW(path.c_str(), GENERIC_WRITE | READ_CONTROL | DELETE, 0, &security, CREATE_NEW,
			FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
		if (raw != INVALID_HANDLE_VALUE) handle_.reset(raw);
	}
	~NewFile() {
		if (!handle_ || keep_) return;
		FILE_DISPOSITION_INFO remove{ TRUE };
		SetFileInformationByHandle(handle_.get(), FileDispositionInfo, &remove, sizeof(remove));
	}
	NewFile(const NewFile&) = delete;
	NewFile& operator=(const NewFile&) = delete;

	bool made() const { return handle_ != nullptr; }
	void keep() { keep_ = true; }

	bool owner_only(const Account& account) const {
		PSID owner = nullptr;
		PACL list = nullptr;
		PSECURITY_DESCRIPTOR raw = nullptr;
		if (GetSecurityInfo(handle_.get(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
				&owner, nullptr, &list, nullptr, &raw) != ERROR_SUCCESS) return false;
		const LocalPtr hold(raw);
		SECURITY_DESCRIPTOR_CONTROL control = 0;
		DWORD revision = 0;
		if (!owner || !list || !GetSecurityDescriptorControl(raw, &control, &revision)) return false;
		if (!(control & SE_DACL_PROTECTED) || !EqualSid(owner, account.sid()) || list->AceCount != 1) return false;
		void* entry = nullptr;
		if (!GetAce(list, 0, &entry)) return false;
		auto* const allowed = static_cast<ACCESS_ALLOWED_ACE*>(entry);
		return allowed->Header.AceType == ACCESS_ALLOWED_ACE_TYPE && EqualSid(&allowed->SidStart, account.sid());
	}

	bool write(std::string_view contents) const {
		DWORD done = 0;
		return WriteFile(handle_.get(), contents.data(), static_cast<DWORD>(contents.size()), &done, nullptr)
			&& done == contents.size() && FlushFileBuffers(handle_.get());
	}

private:
	HandlePtr handle_;
	bool keep_ = false;
};

}

Problem place_private_file(const std::filesystem::path& path, std::string_view contents) {
	const Account account;
	const LocalPtr descriptor = owner_only_descriptor(account);
	if (!descriptor) return failed("今の利用者を調べられません");
	NewFile file(path, descriptor.get());
	if (!file.made()) {
		const DWORD error = GetLastError();
		if (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS) return "もうファイルがあります。上書きはしません";
		return failed("ファイルを作れません");
	}
	if (!file.owner_only(account)) return "この場所では、ほかの利用者に読ませない許可を付けられません";
	if (!file.write(contents)) return failed("書き込めません");
	file.keep();
	return {};
}

}
