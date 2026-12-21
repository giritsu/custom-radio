// Use the scanner's playback formats and paths so the menu and Local Music agree.
static std::vector<std::pair<std::string,std::string>> menu_local_files(const std::wstring& dir)
{
    const auto root=dir+L"\\music";
    std::vector<std::wstring> files;
    scan_music(root,files);
    std::sort(files.begin(),files.end(),[](const auto& a,const auto& b) {
        const auto cmp=CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE);
        return cmp==CSTR_LESS_THAN || (cmp==CSTR_EQUAL && a<b);
    });
    std::vector<std::pair<std::string,std::string>> items;
    items.reserve(files.size());
    for (const auto& file: files) {
        const auto name=file.find_last_of(L'\\');
        if (name!=std::wstring::npos)
            items.emplace_back(narrow(file.substr(root.size()+1)),narrow(file.substr(name+1)));
    }
    return items;
}

using LocalHandle = std::shared_ptr<void>;

static LocalHandle open_local_path(const std::wstring& path, bool directory, DWORD access, DWORD share)
{
    HANDLE h=CreateFileW(path.c_str(),access|FILE_READ_ATTRIBUTES,share,nullptr,OPEN_EXISTING,
                         FILE_FLAG_OPEN_REPARSE_POINT|(directory ? FILE_FLAG_BACKUP_SEMANTICS : 0),nullptr);
    if (h==INVALID_HANDLE_VALUE) return {};
    LocalHandle handle(h,CloseHandle);
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(h)!=FILE_TYPE_DISK || !GetFileInformationByHandle(h,&info) ||
        (info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) ||
        bool(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)!=directory) return {};
    return handle;
}

static LocalHandle open_local_track(const std::wstring& dir,const std::vector<std::wstring>& parts,bool moving)
{
    // Keep parent directories from being renamed or turned into junctions during path resolution.
    std::wstring path=dir+L"\\music";
    std::vector<LocalHandle> parents;
    for (const auto& part : parts) {
        auto parent=open_local_path(path,true,0,FILE_SHARE_READ);
        if (!parent) return {};
        parents.push_back(std::move(parent));
        path+=L"\\"+part;
    }
    return open_local_path(path,false,moving ? DELETE : 0,
                           moving ? FILE_SHARE_READ : FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE);
}

// File IDs can be reused after deletion. Keep a share-delete reference to the original until confirmation.
struct LocalSnapshot {
    FILE_ID_INFO id{};
    BY_HANDLE_FILE_INFORMATION info{};
    bool read(HANDLE h) {
        return GetFileInformationByHandleEx(h,FileIdInfo,&id,sizeof id) && GetFileInformationByHandle(h,&info);
    }
    bool matches(const LocalSnapshot& s) const {
        return id.VolumeSerialNumber==s.id.VolumeSerialNumber &&
               !std::memcmp(&id.FileId,&s.id.FileId,sizeof id.FileId) &&
               info.nFileSizeHigh==s.info.nFileSizeHigh && info.nFileSizeLow==s.info.nFileSizeLow &&
               !CompareFileTime(&info.ftLastWriteTime,&s.info.ftLastWriteTime);
    }
};

// Reversible rename on the very handle whose identity was checked; never overwrite another recovery.
static std::string recover_local_track(const std::wstring& dir,const std::vector<std::wstring>& parts,HANDLE file)
{
    auto path=dir+L"\\removed-music";
    CreateDirectoryW(path.c_str(),nullptr);
    const auto bin=open_local_path(path,true,0,FILE_SHARE_READ);
    if (!bin) return "Could not open the removed-music folder.";
    GUID id{};
    wchar_t tag[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id,tag,40)) return "Could not prepare the move.";
    std::vector<std::pair<std::wstring,LocalHandle>> created;
    for (size_t i=0;i<parts.size();++i) {
        path+=L"\\";
        path+=i ? parts[i-1] : std::wstring(tag);
        if (!CreateDirectoryW(path.c_str(),nullptr)) break;
        auto& handle=created.emplace_back(path,open_local_path(path,true,0,FILE_SHARE_READ)).second;
        if (!handle) break;
    }
    if (created.size()==parts.size() && created.back().second) {
        const auto destination=path+L"\\"+parts.back();
        const auto bytes=destination.size()*sizeof(wchar_t);
        std::vector<unsigned char> data(sizeof(FILE_RENAME_INFO)+bytes,0);
        auto* rename=reinterpret_cast<FILE_RENAME_INFO*>(data.data());
        rename->FileNameLength=static_cast<DWORD>(bytes);
        std::memcpy(rename->FileName,destination.data(),bytes);
        if (SetFileInformationByHandle(file,FileRenameInfo,rename,static_cast<DWORD>(data.size()))) return {};
    }
    // Remove only our newly created empty directories, keeping each parent pinned until its turn.
    for (auto it=created.rbegin();it!=created.rend();++it) {
        it->second.reset();
        RemoveDirectoryW(it->first.c_str());
    }
    return "Could not move the song into removed-music. The file was left in place.";
}

static fm::menu::LocalMove prepare_local_move(const std::wstring& dir,const std::string& key)
{
    const auto relative=widen(key);
    if (relative.empty() || relative.find_first_of(L"/:*?<>|\"")!=std::wstring::npos ||
        relative.find(L'\0')!=std::wstring::npos) return {};
    std::vector<std::wstring> parts;
    for (size_t i=0;;) {
        const auto slash=relative.find(L'\\',i);
        const auto part=relative.substr(i,slash==std::wstring::npos ? slash : slash-i);
        if (part.empty() || part.back()==L'.' || part.back()==L' ' || parts.size()>6) return {};
        parts.push_back(part);
        if (slash==std::wstring::npos) break;
        i=slash+1;
    }
    if (!playable_music_name(parts.back())) return {};
    auto original=open_local_track(dir,parts,false);
    LocalSnapshot expected;
    if (!original || !expected.read(original.get())) return {};
    return [dir,parts=std::move(parts),original=std::move(original),expected]() -> std::string {
        auto current=open_local_track(dir,parts,true);
        if (!current) return "Song moved, is missing, or is in use. Select it again when ready.";
        LocalSnapshot now;
        if (!now.read(current.get()) || !expected.matches(now))
            return "This song changed after selection. Nothing was moved.";
        return recover_local_track(dir,parts,current.get());
    };
}
