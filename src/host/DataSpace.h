// WSA-Next © 2026 Marek Wesołowski - wesmar
// Room for Android's data on its Windows drive (D#309). Android sees a disk of 128 GB or more, but its
// file on Windows (userdata.<n>.vhdx) is sparse and takes space only as Android writes. With no room
// left on that drive Windows cannot store what Android writes: its file system then reads zeros where
// its own structures were, the kernel stops, and Android does not start again.
//
// So Android is told how much it may still store, and keeps the rest of its disk reserved
// (elevate/protocol.h, kRoomMagic): it shows the real free space, and an app that wants more gets "no
// space left" from Android, as on a full phone, long before Windows has to refuse a write. What
// Android writes makes the free space smaller on both sides by the same amount, so the reserve stays
// right by itself; only what other Windows programs store or delete on that drive changes it.
//
// Windows has no notice for free space, and the size of the disk's file does not tell either, as
// Android also fills holes inside it. The drive is looked at when Android starts and each time another
// window comes to the front (WinEvents): the user, whose programs fill the drive, is there then. The
// user is also told, once on the way down below each limit and again only after the space came back.
//
// It goes over the connection of host/Identity.h, open as long as Android runs: images from before
// this read on it and ignore it.
#pragma once
#include <cstdint>
#include <stop_token>

namespace WN::Host {

// WSA's VM started: finds the drive Android's data is on, writes its free space to the log, and warns.
void DataSpaceAtStart();
// The VM ended: the drive is left alone until the next start.
void DataSpaceAtEnd();

// The connection Android hears it on, while this lives.
class DataSpaceLink {
public:
    explicit DataSpaceLink(std::uintptr_t socket);
    ~DataSpaceLink();
    DataSpaceLink(const DataSpaceLink&) = delete;
    DataSpaceLink& operator=(const DataSpaceLink&) = delete;
};

// Follows the windows until `stop`, on its own thread.
void RunDataSpaceWatch(std::stop_token stop);

}  // namespace WN::Host
