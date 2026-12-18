// WSA-Next © 2026 Marek Wesołowski - wesmar
// Android's disks kept still while WSA-Next changes them: a move to another drive (core/DataMove.h),
// a backup or its return (core/Backup.h), a bigger data disk (core/DataSize.h). WSA lets go of the
// disks only some moments after its VM ends, and a WSA that starts meanwhile (an Android app opened
// from the Start menu) would write them while they are copied.
#pragma once
#include "support/Common.h"
#include "support/Handle.h"
#include <Windows.h>
#include <filesystem>
#include <string>
#include <vector>

namespace WN::Core::DataLock {

// One change of Android's data at a time, across WSA-Next's processes (kDataMoveMutex, which the
// host also respects): held from construction to destruction, waiting for one that runs.
class Exclusive {
public:
    Exclusive();
    ~Exclusive();
    Exclusive(const Exclusive&) = delete;
    Exclusive& operator=(const Exclusive&) = delete;

private:
    KernelHandle m_mutex;
};

// Until nothing else has something in `folder` open (the folder included), 15 s at most. As WSA's VM
// ends, WSA lets go of the data within moments: WsaClient of its shared memory, the VM's worker of
// the disks, its device host of the shared folder.
void WaitForHolders(const std::filesystem::path& folder);

// An error about `folder`, with the programs that still hold something in it when there are any.
[[nodiscard]] std::wstring InUse(const std::filesystem::path& folder, const std::wstring& error);

// Android's disks held open for reading with writes denied: a WSA that starts meanwhile cannot open
// them to write, so it fails to start instead of changing them. Taking them fails while something
// writes them.
class Fence {
public:
    // Every disk (*.vhdx) directly in `folder`, in place of what was held.
    bool Take(const std::filesystem::path& folder);
    // These files as well. `renamable`: they can still be renamed in their folder while held (open
    // files in a folder stop a rename of the folder itself). On a failure nothing stays held.
    bool Add(const std::vector<std::filesystem::path>& files, bool renamable);
    void Release() { m_disks.clear(); }

private:
    std::vector<FileHandle> m_disks;
};

}  // namespace WN::Core::DataLock
