# Changelog

WSA-Next has two parts that ship together in one signed manifest, so this file keeps them apart:

- **[WSA-Next](#wsa-next-the-windows-app)**, the Windows app: installer, window, command line, background host and its bridges (Bluetooth, Windows Hello, NFC, USB, keymapper and the rest). Versions like `0.4.2`, on the [`latest`](https://github.com/wesmar/wsa-next/releases/tag/latest) release.
- **[Android 15 image](#android-15-image)**: system, system_ext and product disks, kernel and boot image. Versions like `15.0.20261212.2` (date of the build, then a counter), on the [`components`](https://github.com/wesmar/wsa-next/releases/tag/components) release. The ARM64 preview gets the same changes on [`arm64-preview`](https://github.com/wesmar/wsa-next/releases/tag/arm64-preview), sometimes under its own number.

When reporting a problem, `WSA-Next.exe status` shows both versions. Until 1.0 each part has one current release that is replaced in place, plus one previous Android release kept as `components-<version>` for **Roll back**. History starts with 0.2.9; older changes are in the git log.

## WSA-Next, the Windows app

### 0.6.7 (2026-12-30)

For Windows on ARM, with Android `15.0.20261230.3`. On x64 the current version is 0.6.6.

- **32-bit ARM apps on Windows on ARM, where the processor runs them** - discussion #24. Older apps with 32-bit ARM code only can run on a Snapdragon 8cx: turn on **Android › Performance and graphics › 32-bit ARM apps**, or run `WSA-Next.exe arm32 on`. It is off by default and experimental. A Snapdragon X has no 32-bit mode, so the menu item is grey there and Android runs as it did. If Android does not finish two starts in a row with it on, it goes back to 64-bit apps and WSA-Next tells you.
- **Installing an app with 32-bit ARM code only** now says which switch it needs, on a PC that can run it.

### 0.6.6 (2026-12-30)

With Android `15.0.20261230.2`.

- **The camera of a key map can stay on when you return to a game** - issue #317 by @Fevirre. The camera goes off when another window comes to the front, so that you have the cursor for the game's menus, but nothing told you that, and the mouse seemed to have gone back to swiping. A line at the top of the game now names the key that turns the camera on. If you'd rather find it as you left it, turn on **Android › Keys and mouse in games › Remember the camera when you return to a game**, or run `WSA-Next.exe keep-camera on`. A game you start again always begins with the camera off.
- **The log says more about a key map** - `bluetooth.log` now has whether the key map of the game in front has a camera, its key, and when the camera goes on and off.

### 0.6.5 (2026-12-30)

With Android `15.0.20261230`.

- **Stop WSA also ends a WSA that hangs** - when Android had already shut down but `WsaClient.exe` stayed behind, WSA-Next only said that WSA was not running, and nothing opened any more until you ended that process or restarted Windows. **Stop WSA** and `WSA-Next.exe stop` now give it 30 seconds to close and then end it. The cause of the hang itself is fixed in the Android image below.
- **Up to four joysticks in a key map** - issue #229 by @FFunix. For games several people play on one keyboard, **+ Joystick** in the key map editor can be used again for every player. Each joystick has its own keys, size and finger, and they all move at the same time. A new one takes the first free set of `W A S D`, the arrow keys, `I J K L` and the numeric keypad, and you can change any of them. Key maps you already have work as before. WSA-Next 0.6.4 and older can't read a key map with more than one joystick.
- **A numeric keypad key no longer stays pressed in a key map** - with Num Lock on, a keypad key pressed before Shift and let go while Shift was held left its finger on the screen, because Windows reports its release as an arrow key.
- **Turning the Android drive off no longer waits for Explorer** - pull request #319 by @quxtin. WSA-Next tells Explorer when the drive comes and goes, and an Explorer that didn't answer could hold up the drive, and with it the rest of the background program. Explorer is now told separately, and when WSA-Next closes it gets up to a second to take the last notice.

### 0.6.4 (2026-12-29)

With Android `15.0.20261229`.

- **Android's debug mode is a switch now** - the new Android image is an ordinary user build, as Microsoft's own WSA was, and has the debug mode built in. Root for apps, with `0`, Magisk or KernelSU-Next, turns it on by itself and Android restarts once for it. For developers there is **Android › Developer tools › Debug mode (adb root)**, or `WSA-Next.exe debug-mode on`. With root and the debug mode off, Android has no root at all, and no app can run or reach the files that serve it. Some apps, banks above all, refuse a debuggable Android, and this is the honest way to run them. If you had root on, it stays on through the update.
- **Turning the Android drive off never loses a file** - Windows writes files out a few seconds late. When the drive was turned off or switched to the other mode with a file still open in a program, the last part of that file was gone. This was in every version since 0.2.9. Now the drive stays while something is open there, WSA-Next tells you, and you try again after closing it. The path without a letter goes by itself when the last file there closes within 20 seconds. When WSA-Next itself has to end, for an update, it first gives Windows the time to write everything out.
- **Switching between the drive letter and the path always works** - after a program had opened the drive by its path, Windows kept a dead connection, and the mode without a letter could not start until you signed out.
- **Programs run as administrator always see the drive** - after a quick off and on Windows refused it to them for a moment, and WSA-Next did not try again.
- **The screenshot and mute keys work in a remote session** - discussion #216 by @Mandrake158. Sunshine and Moonlight send keys to Windows as injected ones, and WSA-Next ignored those. The keys of a key map work there now too.
- **An older WSA-Next is no longer asked for the path without a letter** - pull request #305 by @quxtin. A version from before that mode took the setting for a drive letter. It now reads it as off, and WSA-Next says that the installed version has to be updated first.
- **Android keeps to the space Windows really has** - Android sees a disk of 128 GB or more, but on Windows that disk is a file that grows as Android writes. When the drive under it runs full, Windows can lose what Android writes, and that damages Android's file system. WSA-Next now tells Android how much room there is, so Android shows the real free space and apps get a normal "not enough space" in time. This part needs Android `15.0.20261229` or newer. With every image WSA-Next also warns you below 10 GB and again below 3 GB, and `status` shows the free space of that drive.

### 0.6.3 (2026-12-28)

With Android `15.0.20261228.2`.

- **Every file of WSA that WSA-Next changes is signed again** - issue #307 by @charset404. Microsoft Defender put `WsaClient.exe` in quarantine on some PCs. WSA-Next patches four of Microsoft's Windows files, and since 0.5.9 this one was patched after it had been signed, so its signature no longer matched. The other three carried none. All four are now signed after the last change, for x64 and ARM64, and a release that has a file with a broken signature is not packed.
- **The Play button is there for every app that opens** - issue #312 by @OlafKroll. The Apps panel showed it only for an app with a shortcut in the Start menu. Now Android itself is asked which apps open, so the button, a double click and Enter work without a shortcut too.
- **Start menu shortcuts come back after a restored backup** - issue #308 by @muhammadyunus16052. WSA makes the shortcuts of all apps once and remembers that it did. A backup brought that note along, so on a new PC the restored apps never got theirs. WSA-Next now has them made again after a restore, and once also where an app that opens is missing from Windows.
- **Android's storage without a drive letter** - pull request #305 by @quxtin, asked for in discussion #286. **Android › Files and drives › Android storage without a drive letter**, or `WSA-Next.exe android-drive unc`, opens it at `\\127.0.0.1\Android` and leaves the letters alone.
- **The Android drive always comes back** - after it was cut off while a program had a file open there, or while WSA-Next itself was closed hard, Windows held on to the old connection. It then refused the new one because it came from another port, or said for a while that there is no such server, and WSA-Next gave up after a second and a half. It keeps its port now and tries for up to a minute.
- **This PC shows the Android drive as soon as it is there** - pull request #306 by @quxtin. An open **This PC** window is told when the drive comes and goes.
- **Smaller memory needs while Android is unpacked** - the disks are now packed with a window of 128 MB instead of 2 GB, which helps PCs that are short on memory. The download is a little larger for it.

### 0.6.2 (2026-12-28)

With Android `15.0.20261228`.

- **Updates can install themselves** - discussion #299 by @eladavron. **Help › Install updates automatically**, or `WSA-Next.exe auto-update on`. It is off until you turn it on. WSA-Next and Android are then updated while Android and WSA-Next's window are closed, never under a running app. If you start Android in the middle, the update steps aside and goes on later. The signature checks are the same as with a click, your apps and data stay, and a notification says what was installed.
- **The key map's camera and Mouse for games that capture it work together** - issue #293 by @rbmagalhaes2. With both on, a game like ReStrike took the mouse for itself, and the camera's key looked dead. Now the mouse is the camera's while the camera is on, and the game is played by touch. The camera's key gives the mouse back to the game.
- **No finger stays on the screen when a game takes the mouse** - games take it at a click, and the release of that click went to the game instead of the key map. The button stayed pressed until you left the window.
- **More fixes in the key map** - the editor takes clicks also while a game has the mouse. The camera's key works at once after **F12** was pressed with it held. The hints no longer blink in a game that lets go of the mouse every few seconds.
- **Long Bluetooth LE values arrive whole** - issue #292 by @seifwalidsaqr-spec. An app that did not ask for a larger packet size got only the first 20 bytes of a device's longer messages, seen with a Huawei band. WSA-Next now asks for the larger size itself, in the device's name.
- **A Bluetooth device that was reset pairs again** - found with my Galaxy Watch. After a reset the watch had forgotten the PC, but Windows still called it paired, and WSA-Next passed that on. Android said "paired" and nothing worked. WSA-Next now tries Windows' old key on the device first. If the device no longer knows it, the old pairing goes away and the device is paired from scratch. Confirm the code on the device and in every window that asks, Windows may show one of its own. Headphones and speakers keep the pairing they have in Windows.
- **A service a Bluetooth device offers only later is found** - my Galaxy Watch5 Pro opens the channel its app needs in the middle of the setup, after WSA-Next had already read the list of its services, so the setup stopped at 90%. When Android asks for a service that is not in the list, WSA-Next now asks the device again. The watch went through its whole setup with it.
- **Two Windows accounts are noticed** - issue #291 by @MohamedAtef-EG and #69. When you sign in with one account and approve the administrator prompt with another, Windows registers WSA for the other one, and Android never started on your desktop. WSA-Next now says so before the download, together with what to do, and `status` shows it too.
- **A FAT32 or exFAT drive is refused before the download** - Windows cannot register WSA from one, and said so only after everything was downloaded, with a message about a user who signed out.

### 0.6.1 (2026-12-27)

With Android `15.0.20261227`.

Nothing changed in the Windows app itself, the number moves together with Android. Everything new is in the Android image and in the Windows parts of WSA that come with it, listed under [`15.0.20261227`](#15020261227-2026-12-27).

### 0.6.0 (2026-12-26)

With Android `15.0.20261226`.

- **A refused Virtual Machine Platform comes with the way out** - issue #285 by @yosakornw. When Windows would not turn the Virtual Machine Platform on, setup ended with DISM's bare error code. It now also says how to turn it on by hand in **Windows Features**, that a restart comes after it, and which log has Windows' own reason.

### 0.5.9 (2026-12-25)

With Android `15.0.20261225`.

- **Start with Windows stays off when it was turned off in Task Scheduler** - issue #271 by @phanthanhsuong1207. An update looked only at whether WSA-Next's task was there, not whether it was enabled, so a disabled task was made again and ran at the next logon. Now an update leaves a disabled task alone, and one whose logon trigger is disabled or gone too.
- **Start with Windows is easier to find, and works without Bluetooth** - it was only in the **Bluetooth** menu, although it starts everything WSA-Next does in the background, and it was greyed out on a PC without a Bluetooth adapter. It is now also in **Android › Running in the background**, on every PC, and the task's description in Task Scheduler says where it is.
- **A crashed start says what crashed and where** - below "Android did not start", WSA-Next showed only the first fields of what Windows logged, and the exception code and the offset were not among them. Now the line has the program, the module, the code and the offset, which is what tells one crash from another.
- **Setup takes seconds, not minutes, when WSA-Next is running** - an update or a removal with the MSI stood at "Preparing" for up to two minutes. Windows Installer was looking for programs that use WSA-Next's files, and the way WSA-Next's setup had asked for makes Windows go through the whole memory of every running program, twice. The more was open, the longer it took. Setup now uses Windows' newer way: 109 seconds became 2 on my PC. The first update to 0.5.9 still has the old version's half of the wait, and the update from WSA-Next's own window was quick all along.
- **A registration without `WsaProxy.dll` is repaired** - issue #246 by @rescjal, who found it in a dump. Windows keeps a copy of that file of its own, and a registration over an existing one can leave without it. WSA then ends a few seconds after its start, every time, and nothing said why. **Launch**, **Repair** and updates now notice it and register WSA again, and `status` says it too. That was enough on my PC. Where it isn't, they remove the registration first, with the Android data kept, and after that Windows asks again whether Android may use the camera, the microphone and the location. It only acts when Windows has such copies of other packages, and it tries once.

### 0.5.8 (2026-12-23)

With Android `15.0.20261223.2`.

- **Android has time to start on a slow PC** - issues #181, #203 and #225. WSA gives Android two minutes to start and then shuts it down, also when Android is a few seconds from ready. On a slow PC that happened at every start, so WSA never opened and nothing said why. WSA-Next now waits for Android to finish, there is nothing to set, and a fast PC starts as before. An Android that is still not up after 15 minutes is left to WSA again.
- **You can see how far the start is** - after **Launch** the window shows the step Android is at, the seconds so far and how long the last start took on this PC, and says when Android is ready. **Cancel** stops a start you don't want to wait for. `WSA-Next.exe status` has the time of the last start.
- **Bluetooth no longer crashes when Windows is slow** - found in the log of issue #270 by @qaz1qazlol2, where Android's Bluetooth had crashed 32 times in five days. When Android turns a Bluetooth scan on or off, it waits 2 seconds for the answer and then ends its whole Bluetooth. WSA-Next answered only after Windows had started or stopped its own scan, and that takes up to 15 seconds on some occasions (measured on my PC). Now the answer goes out at once and Windows' part runs next to it. The same for the search for devices to pair and for the list of connected headphones. When Windows took a second or more, `bluetooth.log` says so.
- **A start that ends within seconds is said** - issue #46 and pull request #269 by @Xturzin, who found the gap. When Windows started `WsaClient` and it crashed a moment later, WSA-Next had already let go of it, stayed at "Starting Android." and `launch` ended without an error. Now it keeps an eye on that process until Android shows a window. If the process ends before that, the window and `launch` say so at once, with the exit code and what Windows logged about it. The crash itself is still open in #46.
- **Android's drive in Windows comes up at every start** - Android could answer a moment before its file server took connections. Windows was then refused, and `Z:` stayed away until WSA's next start (5 of the last 373 starts on my PC). WSA-Next now tries again.

### 0.5.7 (2026-12-23)

- **Web links can stay in your browser** - issue #135 by @katasandi1234 and discussion #267, where @PurelyAndy traced it. WSA tells Windows which sites the installed Android apps open, and Windows then opens every link to YouTube, TikTok or Google in WSA without asking. The switch in Windows' **Apps for websites** knows only one of those sites, so it changed nothing. **Android › Windows integration › Open web links in Android apps**, or `web-links off`, now turns all of it off, and updates and **Repair** keep it off. It first takes back the list of sites Windows and WSA have kept, which removing the block from `AppxManifest.xml` by hand leaves behind: Windows then asks about every such link, and WSA can crash once. If you did that, this update cleans it up and keeps the links off. It stays on by default, as in Microsoft's WSA. WSA stops for the switch, and Android's data and apps stay as they are.
- **The keymapper's editor shows again after something closed the host's windows** - Ctrl+Shift+K switched the editor on and off, the log said so, and nothing appeared over the game. A close message sent to every window of the background host had destroyed the keymapper's overlay window, and the host never made it again until it restarted. The overlay window now ignores such a close, and if it goes anyway, the next drawing makes it again.
- **The background host ends within seconds, also while Android starts** - its bridges were told to stop one after the other, and one that was just connecting to a starting Android needed 2 to 4 seconds to notice. Together that once took over 12 seconds on my PC, and an update waits 10 before it ends the host the hard way. Now all are told at once. A stop that came while the tray icon was still being made left the host hanging for good, with half of its bridges running and the program file in use; that is fixed too.
- **A WSA that crashed no longer leaves its virtual machine behind** - WSA asks Windows to end its virtual machine when WSA's own programs are gone, also when they crashed. The background host kept that machine open to hear when it ends, and that alone could keep it running without an owner, with its memory, until the host ended too. An Android that runs notices that WSA is gone and shuts itself down, so it took one that could not, as in the first second of its start. The host now learns the end from the registry and holds nothing. The log still says why Android ended, now from Hyper-V's own event log.
- **Stopping a WSA that does not answer really stops it** - when Android had not shut down within 30 seconds, WSA-Next cut its virtual machine off and said that WSA was stopped. WSA's own program took that for a crash and started Android again a second later. Now that program is ended first. An Android that still runs notices it and shuts itself down properly, in under 3 seconds on my PCs, and only one that no longer can is cut off. It also works without administrator rights now, where WSA-Next could only say that it failed.
- **The bridges notice WSA within milliseconds** - Windows has no notification for a new virtual machine, so the host looked for WSA every 5 seconds. It turned out that Windows writes a registry key while it makes the machine, and that can be watched. Bluetooth, the network, the clipboard and the others now start to connect as soon as the machine exists, and nothing runs every 5 seconds while WSA is off.
- **A stop sent right after the host's start is no longer lost** - the host cleared the stop signal as it started, so a stop that came in that moment did nothing, and an update could wait its full 10 seconds.
- **A second Windows Hello or root request right after the first one is no longer refused** - the first one still counted as open for a moment after its answer had gone to Android.
- **No busy loop when the Start menu folder cannot be watched** - with the Start menu redirected to a server that reports no changes, the part that keeps the entries of Android Settings and Android Files could use a whole processor core until WSA stopped.
- **`backup` on the command line writes down the Android release also when WSA-Next is in a folder of its own** - it looked for it in the default folder only, so `restore` then showed the backup without a release.
- **The window's buttons work again when Magisk or KernelSU-Next mode could not be saved** - they stayed grey until the window was opened anew, and the bar looked as if all went well.
- **An app file made to be endless no longer keeps Windows busy** - Explorer shows the icons of `.apk` files, and an icon can be built of other drawings, each used many times. A file of 5 KB made that way kept a processor core busy without end as soon as its folder was opened. Drawing an icon now stops after 5 seconds, and Explorer shows the general icon.
- **The log no longer calls a working Android drive failed** - with Windows' `EnableLinkedConnections` on, Windows itself gives a drive to the programs run as administrator too. WSA-Next then found the letter taken and wrote that the drive failed there, although it worked.
- **The log says which version and which day** - `bluetooth.log` had only times. Each start of the background host now writes its version, the Windows build and the date, and a new day gets its own line.

### 0.5.6 (2026-12-22)

- **Android apps keep their Start menu entries when WSA is registered again** - issue #226. When Windows removes WSA's package, it also deletes what WSA made for each Android app: the Start menu shortcuts, the entries in **Installed apps**, the link and file associations, the icons, and whether WSA may use the microphone, camera and location. With the Android data kept, WSA made them again only for some of the apps, so Google Play Store, Chrome and the other Google apps lost their shortcuts after an update or a reinstall that kept the data. WSA-Next now copies all of it before the package goes and puts it back when the package is registered again. Moving WSA-Next to another folder, as from the zip to WSA-Next Setup, did not move WSA's registration either: Windows answered that the package was registered and left it where it was, because every WSA-Next release has the same Windows part. WSA-Next now sees that, registers WSA again from the new folder and keeps the Android data.
- **Android Settings and Android Files stay in the Start menu after WSA's first start** - whenever WSA makes its apps' entries anew, at the first start of a new installation or for a new Windows language, it deletes every Start menu entry that opens an Android app it does not list itself, and WSA-Next's entries for Android's Settings and Files are such entries. The background host now watches for that and makes them again at once. One you deleted yourself stays deleted until WSA makes its entries anew.
- **A network adapter that claims all of IPv4** - issue #36. Some VPN and loopback drivers give their adapter an address with a /0 prefix. When Windows has to make WSA's network anew, as at the first start after Windows starts, it finds no free addresses for it, and WsaClient closes about 12 seconds into the start without an error WSA-Next could see. WSA-Next now says which adapter it is before it starts Android, in the window's log and on the command line, and `status` lists it. Turning the adapter off until Android has started works around it.
- **"Vulkan for Android apps" off really turns Vulkan off** - WSA reads its Vulkan driver from two places: the registry value WSA-Next sets, and, when that is missing, the choice once made in Microsoft's WSA Settings, which WSA keeps in its own app settings for years. "Off" only removed the registry value, so on a PC where Vulkan had been chosen in WSA Settings, apps kept running on Vulkan while `status` said "off". On my XPS that was D3D12 from 2025. "Off" now writes 0, and `status`, the menu and the #239 warning read both places, as WSA does. Uninstall removes only WSA-Next's own value.

### 0.5.5 (2026-12-22)

With Android `15.0.20261222`.

- **Android without Google: the NoGApps variant** - every release now also comes without Google's apps and services: no Play services, Play Store, Chrome or Google WebView, and AOSP's own WebView in their place. Links open in the Windows browser, as in Microsoft's WSA, and the TalkBack screen reader Microsoft built into WSA stays. Choose **Source › NoGApps (no Google apps)** and press **Update**, or run `install --nogapps`. **Source › Google Play** or `--google-play` goes back. Only the `system_ext` and `product` disks differ, so a switch downloads just those two. Android keeps its data across a switch, and WSA-Next asks first and says what that means: Google apps the Play Store had updated stay in the data as ordinary apps. WSA-Next never puts Google Play in place of NoGApps by itself. When a release has no NoGApps, the window says so and waits until you choose Google Play. `status` shows the installed variant, the Google Play row and registration go away with NoGApps, and the release check accepts either variant, never a mix.
- **What Windows says when WSA does not start** - issues #225, #234 and #246. When Android does not start, WSA-Next now writes below the error what Windows logged about WSA in the last 10 minutes, such as AppModel errors and WsaClient crashes, and whether WSA's capability record is missing. In the window's log and on the command line.

### 0.5.4 (2026-12-20)

With Android `15.0.20261220.2`.

- **Network recovery after sleep** - the Wi-Fi bridge watches resume and Windows network changes, and can tell Android that a route is available even when the DNS servers are the same. Uses notifications only. Needs Android `15.0.20261220.2`.

### 0.5.3 (2026-12-20)

With Android `15.0.20261220`.

- **App settings from the Android apps panel** - discussion #244, suggested by @DavidSu2006. Right-click an app or use its **More** button to open its **App info** page directly in Android Settings. This starts Android if needed and does not use adb.
- **WSA starts again when Windows has lost its capability record** - issue #246, reported and traced by @rescjal. When Windows registers a package it also writes down which capabilities the package may use. A registration that failed half way can leave WSA without that record: `status` looked fine, but Windows refused to start WsaClient (0x800701C4) and Start only said error 1155. **Install**, **Repair**, **Start** and everything else in WSA-Next that starts Android now look for the record and register WSA again when it is missing. Android data stays. **This PC** and `status` show the damage too.
- **Android apps stay in the Start menu when WSA is registered anew** - WSA removes its apps' shortcuts with the old registration and did not create them again when the Android data was kept. It now does at its next start, not only after an uninstall.
- **A link or text to an Android app** - discussion #120, asked for by @gregko. **Android › Windows integration › Send the clipboard's text or link to an Android app…**, or `share --text <text>` and `share --clipboard` on the command line, hands it to the app you pick, the way Android's own Share does. An app that takes no shared text but opens such links, as YouTube does, opens the link. This needs Android `15.0.20261220`; WSA-Next says so on an older one.
- **How WSA runs in the background is a choice of three** - WSA has three modes, and WSA-Next only had a switch for one of them. **Android › Running in the background**, the tray icon's menu and `running always|ready|needed` now have all three: keep Android running, keep WSA ready so apps open quicker, or start WSA only when an app needs it. The second one is WSA's own default on a PC with 16 GB of memory or more: WSA starts with Windows and holds about 1 GB for an Android that waits. Nobody's mode changes with the update, and `status` shows which one is set. Turning **Keep Android running** off also puts back WSA's start with Windows where that is the default; it was left off.
- **adb no longer keeps starting Android** - with adb connected, WSA stopped the idle Android after about 10 minutes, adb's server connected again within seconds, and WSA-Next took that for a wish to have Android back. So Android started anew every 11 minutes for as long as adb's server ran. The background host now tells adb's server to forget Android when WSA's VM ends, and a connection that comes back on its own no longer starts Android. `adb connect` still does.
- **Android gives memory back while Windows is short of it** - so far it was asked only when no Android window was left on the screen. With a window open, it is now also asked when you go from Android to a Windows program with less than an eighth of the PC's memory available, and when Windows announces low memory, at most once in five minutes.
- **Android knows the SIM card's phone number** - issue #28, reported by @naoyan59. With a mobile broadband modem, Android showed the number as unknown even when Windows knew it, because WSA-Next never passed it on. It now does. When the operator stored no number on the card, Windows has none either and it stays unknown.
- **The README undersold the clipboard** - it works both ways, with text and pictures, and takes files copied in Windows. That has been so all along, through WSA itself.

### 0.5.2 (2026-12-19)

With Android `15.0.20261219`.

- **Windows Hello Face in Android apps** - issue #27, reported and traced by @dungzual201. Since 0.2.0 a helper with your own rights asks Windows Hello, but WSA's window still owned the dialog, and with a window of another program as the owner Windows Hello Face answered "failed" on Windows 11 24H2. The owner is now a small invisible window of the helper. WSA's window owns that one in turn, so the dialog still opens above Android's prompt, as it has since #13.
- **One WSA-Next window, also after a double click** - discussion #240, reported by @qaz1qazlol2. Starting WSA-Next while its window is open brings that window forward, but two starts at the same moment, such as a double click on the tray icon, could each miss the other and open a window of their own. They now take turns, so the second one finds the first one's window.
- **Android follows Windows to another network** - with **Local network access** on in WSA Settings, Android had no Internet after Windows moved from one network to another, for example from Wi-Fi to a phone or a modem, until WSA was started again. WSA keeps telling Android the DNS server of the network it started on. The background host now sends Android the DNS servers Windows uses, at the start and whenever Windows' routes or network settings change, through Windows' notifications and without polling. Needs the Android image below.

### 0.5.1 (2026-12-18)

With Android `15.0.20261218`, unchanged.

- **Backups take only what Android uses** - Android's data disks are sparse files, and the backup and the restore copied them with `CopyFileExW`, which writes the holes out as zeros: a backup took more space than Android's data, and a restored disk had lost its holes for good. Both now copy only the data ranges, the way moving the data to another drive already did. On a FAT32 or exFAT drive, which has no sparse files, the copy is still whole. On the command line Ctrl+C now stops a backup, a restore or a move to another drive cleanly, leaving the data as it was.
- **Free unused space** - **File › Android data › Free unused space**, or `compact` on the command line, gives back the space Android's disks hold with nothing but zeros: it reads the data parts of each disk and marks every 64 KB of zeros as a hole, so the bytes stay the same and Android sees no change. Android already gives back what it deletes, so a disk WSA has kept all along frees little, 0.8 GB of 38 GB on my PC. A disk copied with Explorer or another tool, or put back by a restore before this version, frees a lot. Windows' `Optimize-VHD` refuses WSA's sparse disks, hence our own. WSA stops while it runs and starts again if it ran.
- **Android's data in one menu** - backup, restore, moving the data, the disk size and the new **Free unused space** now sit together under **File › Android data**, so the **File** menu stays short.
- **A Vulkan driver WSA-Next didn't set is shown and warned about** - issue #239. WSA Settings and other WSA builds can leave WSA's `VulkanDriver` at `1`, the GPU's own driver, and on Intel Arc WsaClient then closes before Android starts. `status` and `vulkan-apps` show the value as it is, the background host logs a warning, and the window asks once per value: use D3D12, turn Vulkan off, or keep it. Nothing changes without asking, since on NVIDIA `1` works.
- **Launch turns into Stop while Android is open** - discussion #241, asked for by @DavidSu2006. While Android shows a window, the **Launch** button says **Stop** and stops WSA as **File › Stop WSA** does. The window follows Android's windows through Windows' window events, no polling, so the button changes as the first window appears and the last one closes. Android running without a window keeps **Launch**, so it still opens the Play Store or the app chosen for the button (#150); **File › Start Android** (Ctrl+R) always launches. `status` has a new line saying whether Android runs.

### 0.5.0 (2026-12-18)

With Android `15.0.20261218`.

- **A bigger disk for Android's data** - discussion #129, asked for by @Mandrake158. Android keeps its data on a 128 GB virtual disk that WSA never grows. **File › Size of the Android data disk**, or `data-size <size>` on the command line, makes it 256 GB, 512 GB, 1 TB or 2 TB; the command line takes any size up to 16 TB. It is a dynamic VHDX, so its file on Windows still takes only what Android stores and grows as Android stores more. WSA stops for a moment and starts again if it was running, and Android takes the new space as it starts. A disk cannot get smaller again, so the menu offers only bigger sizes, and `status` shows the size and what the file takes. Windows' own `Resize-VHD` refuses WSA's disk because the file is sparse; WSA-Next opens it through the virtual disk API, which accepts such files when asked to. Needs the Android release that comes with it: an older Android keeps 128 GB until it is updated, and WSA-Next says so before it starts.
- **Backups held still while they are copied** - a backup waited only for WSA's VM to end. It now also waits until WSA lets go of the disks, and a WSA started meanwhile by an Android app cannot write to them while they are copied, as when moving the data in 0.4.9. A restore copies the backup next to the current disks first and swaps the names only once the copy is complete, so a failed or canceled restore leaves the data as it was.
- **How WSA stopped goes to the log** - #238, reported by @rbmagalhaes2. With **Stop WSA when the last Android window closes** on, the background host's log now says whether WSA shut down, had to be stopped at once, or could not be stopped at all. A VM that does not end after Android shut down keeps its memory until Windows restarts, and the log shows that now. When the installed Android is not an official release as published, the log also says that none of the background services run for it, not only Bluetooth and Windows Hello.

### 0.4.9 (2026-12-17)

With Android `15.0.20261217`.

- **Android data on another drive** - discussion #235, asked for by @jklhjc. **File › Move Android data to another drive**, or `data-folder <folder>` on the command line, moves Android's data to a folder of your choice on any local NTFS or ReFS drive: the whole `LocalCache` with apps, accounts and files. A junction stays in its usual place, so WSA, Windows and WSA-Next's backups find the data as before. WSA stops while it is copied and starts again afterwards if it was running; on the same drive it is a rename and takes seconds. The disks keep their sparse layout, so a 40 GB `userdata` takes on the new drive what it took on the old one. While the disks are copied, a WSA started by an Android app cannot write to them, and a failed move puts everything back as it was. **File › Move Android data back to its usual place**, or `data-folder default`, undoes it, and `status` shows where the data is. Uninstalling without keeping the data with `uninstall --all` takes the moved folder too. Keep that drive connected: Android does not start without it. It is a junction rather than a hard link, because Windows hard links work only for files on one volume.
- **WSA's leftover copies of verified APKs are deleted** - found while looking into #235. `LocalCache\SharedTemp\quarantine` is Microsoft's own WSA folder for checking APKs before they are installed: when Android verifies an app it installs from Google Play or with Android's package installer, WSA copies each APK there for its check. The `qua*.tmp` files in it are those copies, not viruses or malware. WSA deletes the copy of an app in one APK, but leaves every copy of an app split into several APKs, which is nearly every app from Google Play: on a test PC that was 1,847 files and 10.6 GB in two weeks. The background host deletes them when it starts and each time WSA's VM ends.
- **Mouse buttons held through a capture** - #232, reported by @rbmagalhaes2. A game that let the mouse go and took it again while you held a button lost the button: Android saw it released. Counter Flame does that every three seconds. The held buttons go back to the game as held now. With Android `15.0.20261217` the game also no longer lets the mouse go at all.
- **WSA-Next for standard and domain users** - #231, asked for by @JohnnyLove007. A Windows account without administrator rights can use WSA-Next and Android: the window opens without a UAC prompt, and `stop` and the Bluetooth, Windows Hello, NFC and root bridges work. Such a user finds the VM without the Host Compute Service, which answers only administrators, from its keys in the registry and WSA's memory process. Installing, updating, removing, backups, moving Android's data and turning on Magisk or KernelSU-Next still need an administrator; the window greys them out and says so. An administrator who runs `install --yes` while another user's WSA runs is told to wait, and the install stays registered to the user it was made for.

### 0.4.8 (2026-12-16)

With Android `15.0.20261216.2`.

- **Screenshot and mute keys** - discussion #216, asked for by @Mandrake158. Over any Android window, with the keymapper on or off, `Ctrl+Shift+S` saves a PNG of the app at Android's own resolution, without WSA's title bar, in `Pictures\Screenshots` (the notification opens it), and `Ctrl+Shift+M` turns WSA's sound off and on in Windows; Android's own volume stays as it is. Both keys and the folder are yours to change under **Android › Keys and mouse in games**, and the app in front never gets them. Command line: `screenshot`, `mute [on|off]`, `screenshot-key`, `mute-key`, `screenshot-folder`.
- **Mouse for games that capture it** - #140, asked for by @WoozyDev. A game that wants the raw mouse (a shooter with mouse controls, a remote desktop) found no mouse in WSA, because WsaClient sends the Windows mouse as touches. Turn on **Android › Keys and mouse in games › Mouse for games that capture it** (or `native-mouse on`) and Android gets a mouse of its own: when a game asks for the cursor, WSA-Next holds it in the game's window and sends the movement, the buttons and the wheel to the game as a mouse. Hold Left Alt to get the cursor back for a moment. Off by default, as a game that sees a mouse may switch its controls. Needs Android `15.0.20261216.2` or newer.
- **Memory back to Windows** - `vmmemWSA` no longer holds the whole VM once Android has filled it with file cache. Each time no Android window is left on the screen (all closed or minimized), Android drops the clean file cache no app maps and compacts its memory, and Hyper-V hands the free memory back to Windows: on a 6 GB VM `vmmemWSA` went from 6.1 GB to 2.4 GB half a minute after the window was minimized, and the app went on where it was when it came back. On by default; **Android › Performance and graphics › Give unused memory back to Windows**, or `return-memory on|off`. It gives back the most when Android keeps running in the background (**Android › Running in the background › Keep Android running in the background**, `keep-running on`): with every window closed, Android goes on and `vmmemWSA` stays small. How much comes back depends on the apps that run: the file cache does, the memory apps really use does not. Needs Android `15.0.20261216.2` or newer.
- **Setup closes WSA-Next before it replaces it** - the window and the background host are asked to close first, and only what still runs after 10 seconds is ended, so an update or removal no longer finds `WSA-Next.exe` in use.

### 0.4.7 (2026-12-16)

With Android `15.0.20261216`.

- **The camera follows the mouse at once again** - #221, reported and confirmed by @rbmagalhaes2. The turn cap 0.4.6 added for #207 made the crosshair trail the mouse in shooters, so it is off by default now, as in 0.4.5. A game that loses part of a fast turn gets it back as a setting of its own: `Ctrl+Shift+K`, select the camera, **Tuning**, **Camera turn limit** (about 2.6 for Evil Lands). The keymapper's help in the app explains it in all 20 languages.
- **Arrow keys by their names in the key map editor** - #219, reported by @muhammadyunus16052. The arrows, Home, End, Page Up/Down, Insert and Delete showed as "Num 6" and the like; they show their own names now.
- **WSA-Next's icon on Android app files in small views** - #215, reported by @muhammadyunus16052. In **Small icons**, **List** and **Details** Explorer showed a gear for `.apk` files; it shows WSA-Next's icon there now (the bigger views keep the app's own icon from 0.4.5).

### 0.4.6 (2026-12-15)

With Android `15.0.20261215.2`.

- **Keymapper** - small improvements from #207 (the camera with a fast mouse, gamepad layouts, the editor). Gamepads are not tested on real hardware: we don't have any.
- **The app's own icon in the install dialog** - #210, asked for by @camotim. The "Install Android app" window shows the icon of the app being installed, drawn the way Explorer draws it, instead of WSA-Next's.
- **App icons in Explorer with the zip too** - installing Android from `WSA-Next.zip` copies `WsaApkThumb.dll` with `WSA-Next.exe` into `C:\Program Files\WSA-Next` and registers it the way Setup does (an official build only takes the DLL with the same signature); removing WSA-Next takes it away again.
- **Readable unpacking errors** - an image that fails to unpack names the problem (for example "corruption detected") instead of "Error strings stripped", and running out of memory has its own message.
- **A tidier Setup progress page** - the status line no longer cuts off the bottom of letters (more visible at high DPI), and it no longer flashes Windows Installer's raw templates such as "File: [1], Directory: [9]": every step has a plain text, in all 20 setup languages.

### 0.4.5 (2026-12-15)

With Android `15.0.20261215`.

- **App icons for Android app files in Explorer** - issues #199 and #200, asked for by @muhammadyunus16052. `.apk`, `.apks`, `.apkm` and `.xapk` files now show their own app's icon in Explorer before they are installed, drawn the way Android draws it: adaptive icons cut by AOSP's icon mask, vector drawables, gradients and bitmaps, PNG, JPEG and WebP. Use **Medium icons** or bigger, **Tiles** or **Content**; in **Small icons**, **List** and **Details** Explorer keeps the file type's icon, as it does for photos and videos. The new `WsaApkThumb.dll` runs in Explorer's isolated thumbnail process, so a damaged file can't affect Explorer, and Setup ends that process before an update, so no restart is needed. Setup only: the zip doesn't register it.

### 0.4.4 (2026-12-13)

Windows app update. The Android images are unchanged.

- **Keymapper shortcuts and camera start** - #190. A key mapped to Tab no longer takes over Alt+Tab. Ctrl+Shift+K queues the editor work instead of reading and saving profiles in the input hook. The window watch subscribes before measuring a newly focused WSA window, and the camera's first move no longer waits for the extra frame used by quick MOBA skills.

- **Keymapper tuning** - select a control in the editor (`Ctrl+Shift+K`) and adjust it with sliders. Camera sensitivity, walking speed, joystick radius, touch duration and skill settings stay in each game's profile. Existing defaults are unchanged.
- **Optional Left Shift sprint** - #194. Set a longer drag for joystick keys while holding Left Shift. It is off by default and does not change MOBA mouse walking.
- **Live keymapper language** - the editor follows the Windows app's language choice without a restart, and its layout fits translated labels and help.
- **Gamepad to touch (test)** - use the two analog sticks as touch joysticks and bind pad buttons in the editor for games without native controller support. Needs a DirectInput controller that supports change notifications.

### 0.4.3 (2026-12-12)

With Android `15.0.20261212.3`.

- **ARM-only React Native apps start** - issue #184, reported by @sousclef. Memrise and other ARM-only React Native apps with `extractNativeLibs=false` crashed at start because Android 15 left `lib/arm64` empty and SoLoader only looked inside the APK under `lib/x86_64`. Android now extracts native libraries at install and update whenever they run through the ARM translator.
- **x64 build warns on ARM64 Windows** - issue #183, reported by @glaglaive-commits. Running the x64 build under Prism emulation on an ARM64 PC used to report virtualization off in BIOS; WSA-Next now detects native ARM64 and points to `WSA-Next-arm64.msi` in the GUI, in `status` and on the welcome page of the x64 MSI installer, in all 20 languages.
- **NFC contact readers get full access** - discussion #115, asked for by @xrh0905. Contact smart card readers picked by name are no longer blocked from PIN commands; picking one is the user's decision, with a warning in the CLI and updated consent text in all 20 languages. Also fixed ATQA `0x84` reporting for 10-byte UIDs.

### 0.4.2 (2026-12-12)

With Android `15.0.20261212.2` (no new Android).

- **Ctrl+Shift+K works every time** - issues #177 and #179, reported by @rbmagalhaes2 and @OS4NTzada. When a game opened, WsaClient sometimes brought its window to the front a moment before showing it, and the key mapper decided there was no Android app in front until you switched windows, so the shortcut did nothing. While WsaClient was busy, say with a heavy game starting, the key mapper could drop the game the same way. And holding the shortcut a little longer toggled the editor on every key repeat, so it flashed and ended open or closed by chance. Now it notices the window when it shows up, doesn't wait for WsaClient, and only the first press counts.
- **Launch opens any app** - discussion #150, asked for by @robster2001. Right-click an app in the apps panel › **Use for the Launch button**, or `WSA-Next.exe launch-app <package>`. A launcher such as Lawnchair works too: its home screen opens in a window and the apps started from it open in windows of their own. Leave Microsoft's home app as Android's default home app: a launcher set as the default runs without any window in WSA. WSA has no wallpaper, so the launcher's background is black. In all 20 languages.

### 0.4.1 (2026-12-12)

With Android `15.0.20261212.2`.

- **Screen lock at Android's start** - discussion #172. WSA-Next asks for the PIN, password or pattern in a Windows window when Android starts locked (a pattern goes as the numbers of its dots, 1 to 9 row by row), and Android checks it the same way its own lock screen does. Once it's right, Android's lock screen goes away by itself, no second question. Take your time: WSA waits while the window is open instead of restarting Android after two minutes. In all 20 languages.
- **Unlock window** - after too many wrong tries the countdown now ticks every second, and the input comes back when it ends. A fixed "21 seconds" looked stuck.
- **One unlock window, not a pile** - when Android brings back the apps from before a restart, the unlock window opens once instead of once for every app.

### 0.4.0 (2026-12-12)

With Android `15.0.20261211.3`.

- **Screen lock for Android** - discussion #172, asked for by @robster2001. The image declares a secure lock screen, the Windows Hello bridge tells Android when Windows locks and unlocks, and Android's lock screen follows it. After a start Android always asks for the PIN first, like a phone after a restart. Keep the PIN safe: Android can't be unlocked without it. The help is in all 20 languages.
- **Faster updates** - #171, asked for by @mian196. Each component is unpacked while the next one downloads, the biggest unpack first, so the disk work hides behind the network. With the numbers from #171 (about 1.85 MB/s down) that works out to about 619 s instead of 763 s for a full install.
- **Readable command-line help** - `WSA-Next.exe --help` is grouped by topic, the commands are green, and the descriptions sit in their own column at any console width instead of wrapping from the left edge. **Help › Command line** in the app shows the same, in both themes.
- **Smaller fixes** - unplugging an NFC reader at the wrong moment no longer stops NFC until the next restart, MIFARE Ultralight C tags are recognized, and if saving a USB device's original driver record fails half way, the device can still be switched to WinUSB later.

### 0.3.9 (2026-12-11)

With Android `15.0.20261211.2`.

- **NFC reader for Android** - discussion #115, asked for by @xrh0905. The background host plays the NFC controller (NCI 2.0) on top of the PC's PC/SC reader, and a new NFC HAL in Android talks to it. Android's own NFC service runs on it unchanged. Type 2 tags with NDEF and ISO-DEP cards (Type 4 NDEF too) work; MIFARE Classic, ISO 15693 and FeliCa don't. A modem's SIM and Windows Hello's virtual smart cards are never shared. Turning it on shows what apps can then read, in all 20 languages. `WSA-Next.exe nfc --list-readers` lists the readers, `nfc reader "name"` picks one by hand.
- **USB devices in Android** - PRs #157 and #158 by @sdy623. The device goes across as USB/IP straight over a Hyper-V socket into the Android kernel's VHCI driver. A USB serial adapter keeps its Windows driver, and Android sees a standard CDC-ACM device with the same VID:PID. Android's Settings don't list USB devices, only apps see them: in Serial USB Terminal, for one, open **USB Devices**, pick the **CDC** driver in the device's menu, then **Connect** and allow USB access. A FIDO key goes across with only its FIDO part. A device on Windows' WinUSB driver goes across with its real descriptors. For a vendor-specific device the window can switch Windows to its own WinUSB driver, if Windows offers it, and put the original driver back later; WSA-Next never installs a driver. Keyboards, mice, hubs, storage and network adapters are never shared, and nothing connects again by itself. `WSA-Next.exe usb --list` and `usb --attach <id>` do the same from the command line. Tested with a CH341A serial adapter: Android sees it, and after **Disconnect** its COM port works in Windows again right away.
- **A hardened kernel** - PR #84 by @maartix1, plus three more defaults: kernel stack offset randomization, hardened and randomized slab freelists, and unprivileged BPF off. The kernel also brings the two USB/IP modules, built in one go with it and with KernelSU-Next's module, and checked as one set before they go into the image.
- **The ARM64 preview catches up** - it gets all of the above, and also 0.3.8's Unity 6 fix (MONOPOLY GO and other Unity 6 games draw again) and the KernelSU-Next fix for restarts while Android starts.

### 0.3.8 (2026-12-11)

With Android `15.0.20261211`.

- **Unity 6 games draw again** - Unity 6 games such as MONOPOLY GO showed only a black screen, because they render through `EXT_multisampled_render_to_texture`, which WSA's graphics did not offer. Android provides it now. Checked on MONOPOLY GO, Soul Knight Prequel and Trickcal, which use the new path, and on Pokemon Champions, which draws with Vulkan and is not affected.
- **ARM apps get working ICU** - issue #164, reported by @TaPo4eK228: TikTok's direct messages stayed empty, because its chat database could not load ICU, the Unicode library Android apps use for text search and sorting. The ARM64 translator brings ICU 76 and the 32-bit one brings ICU 72, but Android 15's ICU data is version 75, so ICU in ARM apps had no data. Both translators now get ICU 75 libraries built from the same Android tree as the release.
- **MOBA skills aim on the ground** - issue #166, reported by @rbmagalhaes2: the game's camera looks at the ground at a slant, so a skill aimed up or down the screen drifted off the cursor and flew too far. The key mapper now aims skills and walking through that slant. Around the hero, a skill's green oval is its range: drag its green dot to the side of the circle the game draws while you hold the skill, and its white dot to the circle's top. The white dot sets the slant for every skill of the game. With hints on, holding a skill's key in play shows the oval next to the game's own circle.
- **A safety net for KernelSU-Next on x64 too** - if the module or a KernelSU module stops two starts of Android in a row before they complete, the next start goes on without KernelSU-Next by itself. Turn the mode off and on in WSA-Next to try again. A restart WSA-Next does on purpose, when you change a setting while Android is still starting, no longer counts as such a start: two of them in a row used to hold KernelSU-Next off for nothing. ARM64 has the safety net since `15.0.20261210.4` and gets this fix with its next Android build.

### 0.3.7 (2026-12-10)

With Android `15.0.20261210.3`.

- **KernelSU-Next mode** (x64; ARM64 as a preview from `15.0.20261210.4`) - optional root through KernelSU-Next, with modules, switched on from WSA-Next. Under the hood: KernelSU-Next v3.4.2's kernel module is built in the same run as the release's kernel, with three small patches for WSA (IBT-safe calls, Windows folders and drives are never unmounted for an app, and Android's init is found by its SELinux domain because in WSA it is not process 1). It sits unloaded in the signed images until you turn the mode on.
- **Key combinations in the key mapper** - issue #155, asked for by @rbmagalhaes2: a button, a swipe or a skill can be Ctrl+key or Shift+key (hold the modifier while you press the key in the editor). Ctrl+Q and Q now do different things, and holding Shift to run no longer stops anything else.
- **A MOBA walk joystick with no keys** - issue #155: **+ MOBA** can add a joystick driven only by the right mouse button, so D, F and the other letters stay free for items, recall and spells. Choose it and press four keys if you want WASD as well. New controls no longer land under the hero figure in the editor.
- **A root mode whose app went away gets it back** - after an uninstall that kept Android's data, the background host downloads the Magisk or KernelSU-Next app again instead of logging a missing APK at every start.
- **Installing over ssh or from a service no longer starts a second background host** - such a session is not the user's desktop, so WSA-Next starts the host through its logon task in the user's session, the way Setup does.

### 0.3.6 (2026-12-10)

With Android `15.0.20261210.2`.

- **MOBA controls in the key mapper** - issue #148, asked for by @rbmagalhaes2: **+ MOBA** makes the right mouse button walk your hero to the cursor. Hold it and the hero follows the cursor, click and the hero walks to where you clicked. A hero figure shows up in the editor: drag it onto your hero, and scroll over it if a click walks too short or too far. **+ Skill** goes on a skill button: its key aims from the hero towards the cursor and casts when you let go, the green dot sets how far the skill reaches. Want the right button to attack too? Put a normal button on the right mouse button over the attack button. WASD still works and takes over while you hold it. Made with Honor of Kings, Wild Rift and Mobile Legends in mind.
- **The key mapper no longer eats a CPU core** - on some PCs Windows' compositor clock failed at once (for example with the screen off), and holding a key sent frames back to back. Frames now follow the desktop's refresh then. A finger that goes down also gets a whole frame before it moves, so quick skill presses land where they should.
- **WePlay starts** - issue #147, reported by @dragonnnn8: its anti-fraud library calls a function of Android's x86_64 native bridge from ARM code and crashed about 2 s after start. The translator now answers that call on the x86_64 side.
- **The network no longer drops after a while** - Microsoft's device host (`wsldevicehost.dll`), which runs both Android's network card and its shared folders, ended itself on a shared-folder request it could not read, and Android's network went with it until WSA restarted. It now goes on, as the code it comes from does.
- **Bluetooth scanning no longer times out** - when Android stopped a Bluetooth scan while lots of devices were advertising, the stop could wait behind a report, and Android's Bluetooth restarted after a 10 s timeout. Packets for Android now go out through one writer, nothing waits for Android to read, and old advertising reports are dropped when Android falls behind.
- **Bluetooth comes back on after an update** - every restart of WSA-Next (an update, say) left Bluetooth off in Android until it was turned on by hand. Bluetooth you had on comes back on by itself; Bluetooth you turned off stays off.

### 0.3.5 (2026-12-10)

With Android `15.0.20261210`.

- **Refresh Google Play check tells you what Google answered** - issues #148 and #136, reported by @rbmagalhaes2 and @muhammadazra-ind: Play services check in with Google on their own only every 6.5 days, and a registration reaches the device only at a check-in, so a registered ID could stay refused for days. **Android > Google Play > Refresh Google Play check** now has them check in at once and then reads Google's answer for the device ID. The Google Play row in the window shows until when Google allows the ID: about a day for an ID nobody registered, about 75 days after a registration. When the end is less than a week away the row asks you to register, and when Google does not allow the ID at all WSA-Next says so and offers the registration again. `WSA-Next.exe refresh-google-play` exits with 1 then.
- **Hago starts on PCs with 16 or more threads** - issue #146, reported by @dragonnnn8: Android told apps about every thread of the PC, and Hago's thread pool does not take more than 15. Apps now see at most 8 processors, what a phone has. They still run on all of them, only their own sizing sees 8.
- **Smoother camera in the key mapper** - issues #143 and #145, reported by @rbmagalhaes2 and @Lucifer4466: after a fast turn the camera kept turning for a moment after the mouse stopped. At most one drag's worth of motion now waits for the look finger, the finger is put back at its start in the same frame and goes further before it has to, and the first move after a pause goes to Android at once.

### 0.3.4 (2026-12-09)

With Android `15.0.20261209`.

- **Keep Android running in the background now really does** - discussion #117, reported by @wadeglu853-sys and @Pianism1108, who also sent an ETW trace of the shutdown: WSA still ended Android 10 minutes after the last window closed. WsaClient checks its own mode before it stops an idle VM, and only WSA Settings wrote that mode. WSA-Next now sets it too, together with the startup task, and turning the option off puts back the mode you had before. It takes effect at once, no restart needed, on x64 and ARM64. If you turned it on in 0.3.3, turn it on once more after the update.
- **ARM64 apps with Go libraries start** - discussion #117, thanks @wadeglu853-sys for the log: Go libraries read `/proc/self/auxv`, which under Google's ARM64 translator held the PC's x86 values. Read as ARM64 bits they say the CPU's ID registers may be read, the library tried, and the app closed right after it started (Netfly). Translated apps now get the ARM64 values there that `getauxval` already gave them.
- **Fast camera turns in the key mapper** - issue #137, reported by @rbmagalhaes2: a quick mouse turn in a shooter was lost when the look finger reached the edge of its area, so only slow turns worked. The rest of the motion now waits for the next touch and the camera follows at any speed.
- **Hiding Android apps from Windows hides Android Settings and Android Files too** - issue #138, reported by @mian196: they leave the Start menu with the other apps. WSA-Next's Android menu and the Apps panel still open them.

### 0.3.3 (2026-12-08)

With Android `15.0.20261208.2`.

- **Firefox no longer flashes white after it starts** - issue #123, reported by @farluiz-br: Firefox asks the GPU driver whether the device was reset, using the OpenGL ES 3.2 name of that call. WSA's driver only has the older extension name, and Android's loader then plugged in a stand-in that returned nothing, so Firefox read leftover garbage as a GPU reset and rebuilt its renderer two or three times. The bug is in Android itself (AOSP). The loader now also finds the extension versions of 12 such calls, and the stand-in returns zero for the rest.
- **Register with Google Play after WSA-Next restarts**: WSA-Next got the device ID only when Android started. If WSA-Next was restarted or updated while Android was running, Register waited for Android until the next start. Android now hands the ID over whenever WSA-Next connects.
- **Windows on ARM: Google Play registration and Google's apps** - discussion #24, thanks @teconmoon: the ARM64 images were missing the small app that hands the device ID to Windows, so Register waited forever. It is there now, together with Chrome, Gmail, YouTube, the Google app and Google's WebView, as on x64.
- **Soul Knight Prequel starts again** - issue #99, thanks @muhammadazra-ind for the log: one of the game's threads ends with its stack pointer 16 bytes off. On an ARM phone that thread just ends, but Google's ARM64 translator treated it as a fatal error and closed the game while it loaded. The translator now lets such a call end with the stack pointer it was made with.
- **Android's Files app in the Start menu and the menus** - discussion #103, suggested by @Ismail23-tr: WSA lists Android's own file manager nowhere. It is now **Android Files** in the Start menu and in the apps panel, next to Android Settings, under **Android › Android files…** and in the tray menu, and `WSA-Next.exe files` opens it. It shows Downloads, the shared storage and the PC's drives and folders in `/sdcard/PC`.
- **A click on an Android notification opens the app again** - issue #126, reported by @qaz1qazlol2: clicking an Android notification in Windows' notification center did nothing. Microsoft's notification handler sends the click without the opt-in Android 14 and later require before an app can be brought to the front from the background, so Android blocked it. The click now carries that opt-in, as Android's own notification shade does.
- **App windows close at once**: closing a busy app, Microsoft Edge among them, left a fading window for 5 to 15 seconds. Android waited for the app to pause and then to be destroyed, and when the app did not answer it waited for the full timeouts, holding the next window changes too. The Windows window now goes as soon as you close it, and Android checks the closing again as soon as the pause times out (half a second) instead of after five seconds.
- **Keep Android apps running in the background** - discussion #117, suggested by @wadeglu853-sys: **Android › Keep Android running in the background** (also in the tray menu, or `WSA-Next.exe keep-running on`) keeps apps without a window working until you stop WSA, and WSA starts with Windows. It is WSA's own "Continuous" mode, works at once, and turning it off puts back the mode you had before. It turns off the stop with the last window, and the other way round.
- **Android uses the Windows proxy** - discussion #112, suggested by @Sumire-Heanna: **Android › Android uses the Windows proxy** (also in the tray menu, or `WSA-Next.exe proxy on`, off by default). While Windows uses an HTTP proxy, set by hand, by a setup script or found automatically, Android's apps go through it too, also when the proxy only listens on the PC itself (Clash, v2rayN and the like). WSA-Next follows changes of Windows' proxy settings and of the network, and Android goes direct again when Windows uses no proxy. `WSA-Next.exe proxy` shows the proxy Windows uses now.
- **Keymapper help** - issue #102: the help in the editor now explains swipes and what the mouse wheel changes for each control.
- **Grouped Android menu**: the long Android menu is now grouped into submenus (Google Play, Files and drives, Windows integration, Performance and graphics, Keymapper, Running in the background, Root and Windows Hello, Developer tools) with Android Settings and Android Files at the top.
- **Deleted desktop shortcut stays deleted on updates** - issue #128, reported by @ChuZhenMok: a fresh install still puts WSA-Next on the desktop by default, but upgrading an installation where you removed the desktop shortcut no longer puts it back.

### 0.3.2 (2026-12-08)

With Android `15.0.20261208`.

- **Mouse clicks in apps that ignored them** - issue #113, reported by @loganhub142: WSA turns the Windows mouse into injected touches, and Android gives every injected event the device id of no device. Apps that only take input from a real device ignored every click, WhatsApp Business on its registration screens for one. The mouse now comes from Microsoft's own virtual touch screen in the VM, so these apps take clicks, hover and the wheel like any other. Other injected input, keys and the keymapper are unchanged. I registered a new number in WhatsApp Business with mouse clicks only.
- **Swipe controls and timed taps in the keymapper** - issue #102, requested by @ShihabUddinX: the editor, <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>K</kbd>, has a new Swipe control. Drag its arrow to set the direction and distance, and use the scroll wheel to set how long the swipe takes. Tap buttons can now do a short timed press set the same way, instead of holding for as long as the key is down.
- **No media scan of the shared Windows drives**: Android's media scanner walked whole Windows drives shared under `/sdcard/PC` and could stay busy for a long time on big disks. It now skips them. Android's own folders and the shared user folders are scanned as before.

### 0.3.1 (2026-12-07)

With Android `15.0.20261207.4 / 15.0.20261207.3`.

- **Refresh cached Google Play certification verdict** - issue #105, reported by @gregko: after registering the GSF ID with Google, Google Play Services could keep showing "This device isn't Play Protect certified" from its cached verdict. <kbd>Android</kbd> › <kbd>Refresh Google Play check</kbd> - or `WSA-Next.exe refresh-google-play` - clears the cached Google Play Services, Google Services Framework and Play Store app data without touching installed apps or accounts so Google Play re-checks certification right away.
- **Translated ARM64 video players calling `ANativeWindow` hooks directly on x64** - issue #107 and PR #108 by @gua835: `Surface.cpp` in `libgui` now registers the 12 `ANativeWindow` C function pointers with `berberis::MakeTrampolineCallable` in translated ARM64 processes on x64, preventing `SIGSEGV / SEGV_ACCERR` crashes and frozen video playback in apps that call `<system/window.h>` inline helpers directly, such as ByteDance TTPlayer / Douyin.
- **Windows 11 26H1 build 28000 support on ARM64** - reported by @teconmoon in discussion #24: the ARM64 `WsaClient.exe` in `arm64-preview` now carries the ARM64 equivalent of the 26H1 `WSAPatch` alongside the AMSI fix, and `WsaClientPatched` now checks PE headers for both x64 and ARM64 clients.
- **AV1 decoder leak fix also lands on ARM64** - issue #101: ARM64 release `15.0.20261207.3` now includes the `OmxInfoBuilder` patch skipping `OMX.android.latte.av1.decoder` alongside the `#105` and 26H1 fixes.
- **Keep tall popup menus open over the menu bar**: moving the pointer up inside a tall popup menu that overlaps the menu bar no longer closes or switches menus prematurely.

### 0.3.0 (2026-12-07)

With Android `15.0.20261207.2`.

- **Windows drives and folders inside Android** - discussion #90: open Android > Windows drives and folders in Android, or run `WSA-Next.exe windows-folders`, to pick any local Windows drive or folder. Everything you choose appears read-write inside Android under `/sdcard/PC/<name>`, served over Hyper-V vsock by a separate process running with your standard user token - never elevated, so Windows still enforces your normal file permissions. Off by default, and works on Windows 10 as well as Windows 11.
- **Files copied to `Z:` appear in Android apps right away**: when Android's storage is mounted as a drive in Windows, `wsa-smbd` watches `/sdcard` for files added, changed or removed over SMB and asks Android's MediaStore to scan them immediately, so Photos, Gallery, music players and file pickers see new files without a reboot. Both `PC` and `Windows` are hidden from `Z:` so mounting both directions never creates a loop.
- **More reliable `Z:` reconnect after cold boot**: mapping the Android drive now retries briefly when Android's SMB daemon is still coming up.
- **One linker entry in `/proc/self/maps` for translated ARM64 apps** - issue #94: `ndk_translation` now collapses duplicate `/system/bin/linker64` mappings on x64 so apps that inspect `/proc/self/maps` for a single linker region, such as HoYoLAB CN, start cleanly.

### 0.2.9 (2026-12-07)

With Android `15.0.20261207`.

- **Android's storage as a drive in Windows** - discussion #90: mount Android's `/sdcard` as `Z:` in Explorer on Windows 11 24H2 or newer.
- **Send files to Android apps** - discussion #93: Explorer Send to > Android app, or `WSA-Next.exe share --package <package> <file>`.
- **Per-installation Android serial number**: `ro.serialno` is generated per user via DPAPI and kept across updates.
- **`uninstall` waits for WSA-Next Setup** when removing the MSI.

## Android 15 image

### 15.0.20261230.3 (2026-12-30)

For Windows on ARM. The first three changes come to x64 with its next image.

- **OpenGL ES 3.1 runs on the graphics card's own driver** - discussion #24, noticed by @Merlinox95 on a Snapdragon X, who sent the logs. Windows can list one graphics card twice: with its own Vulkan driver, and through Dozen, Microsoft's Vulkan on top of Direct3D 12. ANGLE, which draws Android's OpenGL ES, took the first of the two, and Dozen gives it OpenGL ES 2.0 only. I got the same result on an Intel Arc 140V with Dozen listed first. Now the card's own driver goes first. If a Vulkan driver offers less than 3.1, Android uses Direct3D 11 and OpenGL ES 3.0. The newer NT handles for textures, added in 0.6.5, are used on Intel only, where they are needed. I have no Snapdragon here, so a report from one is welcome.
- **Which graphics driver is used** - with **OpenGL ES 3.1 (experimental)** on, every start writes `opengl-es-3.1.txt` next to Android's logs in `LocalState\diagnostics`: whether 3.1 is on, the reason if it isn't, and the Vulkan drivers this PC has. It helps in a report about graphics.
- **Windows Hello waits for Android's lock screen** - discussion #24, noticed by @Merlinox95. Android's lock screen can prepare the fingerprint before it is shown. It now says that it is the lock screen then too, so Windows Hello is asked once the lock screen is really there. Apps are asked for as before.
- **One ARM64 image for older and newer Snapdragons** - discussion #24. It now carries Android's 32-bit part for processors that still run 32-bit ARM code, such as the Snapdragon 8cx. I made one shared image on purpose: two separate ones would sooner or later get different fixes. The price is a download about 68 MB larger, also on a Snapdragon X, which has no use for that part. It stays off until you turn it on in WSA-Next, and Android's own services are all 64-bit.

### 15.0.20261230.2 (2026-12-30)

- **A touchpad scrolls along with your fingers** - issue #283 by @arasif10. Since 15.0.20261226 a list went as far as the fingers did, but it came late: WSA played every bit of the movement as a swipe of 150 ms and made a pause after each, so a quick movement showed only after a quarter of a second. Now the finger on the Android side stays down and follows the touchpad 30 ms behind it, goes a little further than before, and the list stops where your fingers stopped. A mouse wheel scrolls exactly as before.
- **Big ARM games no longer end after half an hour** - issue #323 by @rbmagalhaes2, with Honor of Kings. Google's ARM64 translator had about 740 MB of address space for the code it translates and never gives any of it back. When that was used up, it closed the game with `CHECK failed` at `mmap_posix.cc:127`. It has three times the room now. I found it in the log and with a small test program of my own; I have not run the game itself.
- **Android Auto with the Desktop Head Unit** - issue #322 by @dphans, who found all three crashes, their places and the fixes. Android's window manager divided by zero for the display of one pixel that Android Auto starts on, SystemUI crashed over and over because of a task on a display that belongs to Android Auto alone, and on Windows on ARM the video encoder had no way to take its pictures from a surface. The last one also stopped other apps that record the screen there.

### 15.0.20261230 (2026-12-30)

Only the Windows part of WSA changed. Android itself is the one of `15.0.20261229`.

- **OpenGL ES 3.1 on Intel graphics** - with **OpenGL ES 3.1 (experimental)** on, Android stayed at 3.0 on Intel, because Intel's Vulkan driver refuses the kind of texture handle that WSA uses. On my own Intel laptop it seemed to work all along. The reason was OBS Studio: with its capture library in the process, the driver takes them. Intel's driver always takes the newer NT handles, so Android's windows are shared that way now, on every Intel GPU and without OBS. NVIDIA works as before. Checked on an Arc 140V, a UHD 630 and a GTX 1650. AMD keeps the old handles where its driver takes them and gets the new ones where it does not, but I have no AMD GPU to try it on.
- **WSA closes completely and starts again** - when WSA closed right after several apps, `WsaClient.exe` could hang without a window, and every later start of WSA went to that process and opened nothing. A thread of Microsoft's graphics host was still cleaning up after the closed apps when the picture it needed was already gone. It gets to finish first now. x64 and ARM64, checked on x64.

### 15.0.20261229 (2026-12-29)

- **A user build with a debug mode** - up to now every image was a debuggable one, because root for apps needs that. The new one is a user build, asked for in discussion #282 by @REXHAluck: `ro.debuggable=0`, no `adb root`, no root domain in the SELinux policy, and apps can neither run `0` nor reach the daemon behind it. The same image carries the policy of a debuggable build as well, and Android's init takes it at the starts for which WSA-Next has switched the debug mode on.
- **What WSA-Next does in Android no longer runs as root for apps** - installing apps from Windows, the unlock window, memory given back and the Google Play registration ran in the same root domain as `0`. They have a small program of their own now, `wsa-helper`, with only the rights they need, so they work the same with root on or off.
- **/data is never bigger than its drive on Windows** - WSA-Next sends Android the room left on the Windows drive, and Android keeps the rest of its disk reserved in ext4. Free space in Settings, Play Store and every app is then the real one, and a write that would not fit fails cleanly before anything is lost.
- **Android starts with a full /data** - the last 128 MB belong to Android itself now, as on a phone. Until now, once apps had filled the disk, the system could not write its own files either and started over and over.
- **adb asks on Windows about every new computer** - in the debug mode too. The older images let every key in without a question.
- **Vulkan for Android apps leaves other programs' Vulkan layers out** - issue #303 by @DavidSu2006. Overlays, recorders and graphics drivers register libraries that Windows loads into every program using Vulkan. The Vulkan of all Android apps runs in one process, so a library that fails there takes Android with it. On a laptop with an AMD and an NVIDIA GPU, Android was gone as soon as Chrome started, and such a library is the likely cause. I saw the same with one I made to fail. Android's Vulkan no longer loads them, so the switch can stay on for games.

### 15.0.20261228.2 (2026-12-28)

- **WSA survives an input method that closes its own window** - issues #310 by @SMFDrummer and #311 by @change-48. When the start window closed while an input method such as DoubaoIME was active, `WsaClient.exe` was told about a window that no longer existed and ended itself, with Android already running. It now lets Windows handle that message.
- **Time zones of 2026** - Android had the rules of early 2024. It has `2026f` now, with the new clocks of British Columbia, Alberta, Manitoba, the west of the Northwest Territories, Cuba, Morocco and Paraguay.
- **The right clock in British Columbia** - pull request #301 by @petero-dk for ARM64, and the same for x64. Windows has a new time zone for the province which its own library cannot translate yet, so Android fell back to UTC.

### 15.0.20261228 (2026-12-28)

- **Games with ASTC textures draw their world** - issue #300 by @gdk2323. In Rio Rise the menus were fine, but the 3D world was black. Android listed the ASTC formats and then refused every such texture. The graphics library on Windows did not know them on Direct3D 11, and Microsoft's part in between left their name off the list. Both are fixed, for OpenGL ES 3.0 and 3.1.
- **A valid certificate for keys kept in software** - pull request #297 by @quxtin. Apps that ask Android to prove where a key is kept got a chain with a certificate that expired in January 2026, from Microsoft's vendor disk. It has Google's current one now, on x64 and ARM64. The keys are still reported as kept in software, which is what they are.
- **Apps see files that other apps save** - issue #295 by @gregko. An app that watches a folder in Android's storage got no word of files saved there through MediaStore. The kernel now has the part of Google's Android kernel that sends the watch to the real file (`FUSE_CANONICAL_PATH`), and the events are the same as in Google's emulator. Folders of Windows in `/sdcard/PC` report what Android's apps write there, as before.
- **Android can save files in the Windows folders again, also with data from an older WSA** - when Android's data came along from another WSA, `/sdcard/Windows` and `/sdcard/PC` showed the files and let apps change them, but no app could make a new file or folder there. The folder WSA copies the access label from had an old label without MediaProvider's own part. It is corrected at every start now, before anything is mounted.
- **Links open in Chrome also with data from an older WSA** - WSA 2407 had one browser, which sent every link to Windows, and Android's data that came along from it kept that choice. Samsung's sign-in then opened in the Windows browser and said "Browser not supported". Chrome takes over once at the first start of this version. If you like the Windows browser better, pick it in **Settings › Apps › Default apps › Browser app**, and it stays. The variant without Google apps is not changed.
- **Apps that expect Wi-Fi Direct start** - Samsung's Galaxy Watch manager crashed at its start and showed only a white page, because Android had no Wi-Fi Direct service. The service is there now. It stays off, since WSA has no Wi-Fi adapter of its own, so sending files over Wi-Fi Direct does not work.

### 15.0.20261227 (2026-12-27)

- **ReStrike starts, and so can other ARM64 apps that check themselves** - issue #288 by @rbmagalhaes2. It showed Unity's "failed to load libunity.so" and closed. The game compares the system files in its memory with the ones on the disk, and opens them through their folder. That way WSA's ARM64 translator gave it the x86_64 `linker64`, not the ARM64 one. Right after the sign-in it closed again, because one way to ask the system about the CPU (`prctl(PR_GET_AUXV)`) still answered for the PC's Intel or AMD processor. Files, CPU features and the memory map are the ARM64 ones now whichever way an app asks. x64; ARM64 PCs run these apps without a translator. **Careful with your account:** the game starts, but it banned mine for good the next morning, as "third-party software". I had root and debugging tools in that Android, so I can't tell if WSA alone is enough for it. Ask its developers before you sign in with an account you care about.
- **ARM64 apps get exact results from more instructions** - I ran the same 15,000 ARM64 instructions through WSA's translator and on a Raspberry Pi 5 and compared them. Swapping one or two bytes between threads (`swpb`, `casb` and their family) left old bits in the result, and an app that uses them for a lock could wait forever. A few instructions every ARM64 CPU has, such as `fcvtzs` to fixed point in a SIMD register, closed the app. Both are corrected, and loads, stores, atomics and integer math now agree with the Pi on every bit. x64.
- **ARM64 apps that handle their own memory faults keep running** - some apps protect a page and make it readable at the first touch. If that touch was a copy with SIMD registers, WSA's translator closed the app and never asked it. Now the app's handler gets the fault, with the same address and registers as on a phone, and `brk` gives SIGTRAP as it should. x64.
- **Vulkan games no longer take WSA down while they load, and no texture stays empty** - this one was my own mistake, in every release since `0.5.6`, with **Vulkan for Android apps** on. That release moved the unpacking of ASTC textures to the CPU, and the CPU part of gfxstream only knows a texture that comes whole and in one piece. A cube map or a texture array made it read past the end of its data, Direct3D gave up and WSA closed with every app in it. A texture sent size by size or in parts stayed black. Now the CPU takes what it can do and the GPU the rest. I wrote a test that uploads textures in 11 ways and checks every pixel: 2 of them were right before, now all 11 are. x64, checked on Intel and NVIDIA.
- **A bad drawing command of one app stays with that app** - all Android apps with Vulkan share one Direct3D device, and Direct3D gives the whole device up when it gets a command list with an error in it. WSA-Next's Vulkan driver now leaves such a list out, so that app may lose a frame and the others go on. x64 and ARM64, checked on x64.
- **Closing a Vulkan app no longer freezes Android** - when a game with Vulkan was closed or killed in the middle of a frame, one of its threads could wait forever for a command that never came, and with it everything Android shows, until WSA was restarted. Even **Stop** took half a minute from there. I found it when Stick War was closed at the wrong moment, and a small test app killed while it draws did it at the first try. Now WSA lets such a thread go after 2 seconds. 60 apps killed that way, no freeze. x64 and ARM64 (Windows part, `gfxstream_backend.dll`), checked on x64.

### 15.0.20261226 (2026-12-26)

- **Live TV no longer stops Android** - issue #287 by @0o-Sam-o0, whose traces showed where everything waited. A lot of live TV is interlaced H.264, and Android stopped at the third picture of it: Windows makes two pictures out of each interlaced one, Microsoft's `WSACodecs.dll` took only one of them, and the decoder then waited forever while every app waited for the decoder. IPTV apps such as TiviMate froze together with the rest of Android until WSA was restarted. Now both pictures are taken. Streams that switch between 720p, 1080i and 576i play through, also with fast channel changes. x64 (Windows part, `WSACodecs.dll`); ARM64 decodes video another way.
- **Graphics memory of closed windows and videos comes back** - issue #217 by @relvinarsenio. Every closed Android window left about 40 MB of graphics memory behind and every video or TV channel 75 to 105 MB, until WSA stopped. Microsoft's graphics host kept a reference to each texture it had shown and never let go of it. 24 windows opened and closed took WSA from 307 to 1255 MB on Intel graphics and from 317 to 1221 MB on an NVIDIA card with the old file. With the new one it stays level on both. x64 and ARM64 (Windows part, `gfxstream_backend.dll`), checked on x64.
- **A touchpad scrolls as far as your fingers move** - issue #283 by @arasif10. Android apps get the Windows wheel as a finger that swipes, and WSA always moved it as far as one notch of a mouse wheel. A touchpad sends many small steps, so the smallest move threw the list by a whole screen. Now the finger goes as far as the touchpad says, and moving a little to the side no longer cuts a scroll short. A notch of a mouse wheel goes as far as before. x64 and ARM64 (Windows part, `WsaClient.exe`), checked on x64.
- **Google Play refreshes itself after an update of Android** - issue #284 by @ABDO-TECK, who found the order of events in the log. After an update Play services see a new build and ask Google about the device before they have told Google about that build. Google refuses, and on some PCs Play Store kept showing that until you ran **Refresh Google Play check**. Now the refresh follows an update by itself, once, as soon as Android is online. If Play Store is open right then, it closes once.

### 15.0.20261225 (2026-12-25)

- **Android starts on PCs whose processor repeats its random numbers** - issue #225 by @Richy45, whose second trace had the whole kernel log. On some AMD processors the `RDRAND` instruction gives the same number every time once the PC has slept. Android checks its cryptography library early in the start, that check saw the same number twice, and Android switched itself off about 7 seconds in, every time. Android's `init` now tests the instruction itself, and where it can't be trusted, the library takes its random numbers from the kernel. I have no such PC, so I made `RDRAND` answer with one number under the same check here: it fails with the same message, and passes with the fix.
- **Android no longer waits for an answer about the microphone** - after an installation Windows asks whether Android may use the camera, the microphone and the location. Android opened the microphone once while it started, only to see if it was there, and that waited for your answer. When the question was behind another window, or you were away from the PC, Android restarted itself every 65 seconds and never came up. Now it starts without the answer, and Windows asks about the microphone when an app first records.
- **Accessibility and keyboard settings open in Android** - issue #276 by @sour-kgp. An app that needs its accessibility service turned on sends you to Android's settings, and WSA opened the page of Windows Settings instead, where that can't be done. The same happened with Android keyboards. Both now open Android's own page.
- **Refresh Google Play check also reaches Gmail and the Google app** - issue #278 by @ahmedjamalzaki, who found that the Google app went on refusing after Play Store worked again. These apps keep Google's answer in a file of their own, and the refresh now removes that one too. Nothing else of theirs is touched, and their notifications go on.
- **WSA starts on PCs where it crashed after a second** - issue #46 by @Xturzin, whose trace showed the exact spot. Before anything of Android, WSA's own program starts Microsoft's crash report helper and asks Windows to run it in efficiency mode. When Windows refused that, WSA ended with `0xC0000409` in `ucrtbase.dll`, before the virtual machine existed. The helper has nothing to do with Android, so a refusal no longer stops the start. I forced the same refusal on my PC: the old file crashes in the same place as in the report, with the new one Android starts. x64 and ARM64 (Windows part, `WsaClient.exe`), checked on x64.

### 15.0.20261223.2 (2026-12-23)

- **Picture and network no longer freeze, and files in shared folders stay whole** - Microsoft's device host (`wsldevicehost.dll`) runs Android's graphics card, network cards and shared folders. It kept up to 128 windows into Android's memory for later, also when Android had given that memory back to Windows and got new pages for it since. A device then read a request that was no longer there and stopped until WSA started again, or it read and wrote file data in the wrong pages, and nothing noticed. In a test that uses and frees 3 GB twice, up to 816 of the 4096 pages of a new file in a shared folder were wrong. Android's own disk was never affected, and Microsoft's WSA has the same fault. The device host now keeps no window longer than its request, and the kernel puts everything the devices read and write into 16 MB it never gives back, which one window covers for good. The same test finds no wrong page in 1.2 million. It is faster too: on my PC shared folders went from 85 to 90 MB/s to 400 to 600, and a round trip to the graphics card from 160 to 100 microseconds. Memory still goes back to Windows. x64 and ARM64 (Windows part, `wsldevicehost.dll`, and kernel patch `0007`).
- **Copying files from Android's drive in Windows works** - with `Z:` on (**Android's storage as a drive in Windows**), copying a file from Android to the PC could end with "Invalid Signature". Windows asks for the file's security descriptor along the way, and the kernel's SMB server signed only half of that answer, so Windows refused it. The fix is from the main Linux kernel, by ChenXiaoSong, and is not in the 6.18 series yet, so I carry it as kernel patch 0008. The files were never damaged. x64 and ARM64.
- **Linux 6.18.68.2** - Microsoft's newest LTS kernel for WSL, up from 6.18.64.1, with my patches moved over. It brings four rounds of upstream fixes, among them for virtio, virtiofs, FUSE and Hyper-V's vsock, the parts Android in WSA stands on. The network card's driver, for one, no longer lets a device report more data than its buffer holds. x64 and ARM64.
- **Apps with a mostly black window are drawn whole** - issue #270 by @qaz1qazlol2. In FlClash the dashboard was black, only a round button in the corner was there, and the app could be used blind. Microsoft's graphics host copied the finished picture into the window with the app's own clipping still on, so only the last clipped part arrived. It hits apps that ask for a window with 4x antialiasing, as Flutter's newer renderer does. Fixed in `gfxstream_backend.dll`, x64 and ARM64.
- **Bluetooth survives sleep** - the other half of the crashes in the log of issue #270. When the PC went to sleep in the middle of a Bluetooth command, Android found the time for the answer long over on waking, although the answer was already there, and ended its Bluetooth. It now looks once more before it gives up, and a command has 10 seconds instead of 2.
- **Windows Hello stays after the screen lock is turned off** - issue #268 by @muhammadyunus16052. Android deletes the fingerprints together with its screen lock, and Windows Hello is one of them for Android. It came back only at Android's next start, now it does at once. A Windows Hello you remove yourself while a screen lock is set stays removed.
- **Android says when it is really ready** - issue #225. It tells WSA-Next when its boot is complete and when Microsoft's part of it runs, so WSA-Next knows how long to wait. A slow PC needs both, this release and the new WSA-Next.
- **No more kernel warning at every start in KernelSU-Next mode** - the module queued a job it had never set up, because WSA's init is not process 1. It did no harm, but every start had a stack trace in its log.

### 15.0.20261223 (2026-12-23)

With WSA-Next `0.5.7`. Needs WSA-Next `0.4.1` or newer.

- **Games that draw from two threads no longer take WSA down** - discussion #24, reported by @Merlinox95. Games often draw with one OpenGL ES context and load with a second one that shares its objects. Microsoft's gfxstream noted only that a program was in use, not by how many contexts. When one context let go of a program and the game deleted it, the other one still drew with it, and its next switch to another program made gfxstream read an object that was gone. WsaClient crashed, and Android with it. Mobile Legends on ARM64 did that whenever the second hero's model came up. Two contexts sharing one program crashed WSA on x64 in the same place. Fixed for x64 and ARM64 (Windows part, `gfxstream_backend.dll`), and checked on x64, as I have no ARM64 PC.
- **No black window for an activity nobody can see** - issue #196, reported by @gregko. Some apps start a short-lived activity that is meant to be invisible, with a transparent theme and touches passing through, to do work Android allows only while an activity of the app is visible: a WebView at full speed, the clipboard, a share or sign-in handoff. On a phone nothing shows. WSA, Microsoft's too, gave each such task its own Windows window, all black, for as long as the work ran, and closing it ended the work. Android now tells WSA's shell when every window of a task is transparent and none takes touches, and the task gets its Windows window only once that changes, for example when the activity opens a dialog. Android still treats the activity as visible, so the work runs at full speed.

### 15.0.20261222.2 (2026-12-22)

With WSA-Next `0.5.6`. Needs WSA-Next `0.4.1` or newer.

- **Network on PCs where WSA's network device has no IPv6** - issue #262, reported by @ABDO-TECK. Without **Local network access**, WSA's network device can come up with an MTU below 1280, IPv6's minimum, and the kernel then has no IPv6 on it. Android failed every IPv6 setting, cleared the interface's address and started it again about every 50 ms, so it had no network at all and filled its log. It now goes on with IPv4 alone there.
- **adb lets a computer in that connected early** - issue #262. Microsoft's component that confirms a new adb key is not there before Android unlocks its user, and adbd waits for that one answer before it asks about any other key. An adb server that connected while Android was starting stayed unauthorized until Android started again; the confirmation now runs again once the user is unlocked.
- **Video in Vulkan games shows the current frame** - issue #205. Microsoft's gfxstream refreshes the Vulkan copy of a reused video buffer only when an app first imports it. A game drawing with **Vulkan for Android apps** got old frames from the decoder's small buffer pool, and its menu video jumped back every few frames, clearly on NVIDIA. Dozen now sends every whole frame to that copy as well (host graphics, `vulkan_dzn.dll`).
- **Closed videos give their memory back** - issue #205. Microsoft's gfxstream never deleted the decoder behind a hardware video decoder Android closed, so each one kept its whole Media Foundation pipeline in WsaClient (about 135 MB for Stick War's menu video). Most apps close a decoder now and then and it went unnoticed, but a Unity game with **Vulkan for Android apps** opens a new one every few seconds: WsaClient grew from 1.8 to 8.1 GB in five minutes on Intel and by 2.5 GB in two minutes on NVIDIA, until the GPU ran out of memory or WSA could not stop. The decoder is now freed when Android closes it (Windows part, `gfxstream_backend.dll`).
- **Units in Vulkan games are there again** - issue #205. With **Vulkan for Android apps** the PC's GPU has no ETC2 textures, so Microsoft's gfxstream unpacks them with small GPU programs. The one for ETC2 with alpha was built for a single block per run while gfxstream starts it for 8 by 8 blocks, so it filled one block in 64 and left the rest of the texture transparent. In Stick War the miners and soldiers were invisible, only their shadows and selection marks showed. The whole texture is unpacked now, checked on every size and mip level (Windows part, `gfxstream_backend.dll`, also ARM64).
- **Vulkan games no longer show old frames** - issue #205. gfxstream let Android hand over a finished frame without waiting and gave it a fence that could signal before the frame was copied into the buffer Windows shows. The window then showed an older frame again: loading bars went back and forth, a cursor hand trembled, red frames flashed during loading. Android now hands frames over the synchronous way, and no frame comes back in the same test (also ARM64).
- **Vulkan games load as fast as with OpenGL ES** - the PC's GPU has no ASTC textures either, and gfxstream unpacked them on the GPU at about 10 megapixels a second with real game textures: over a second for one large texture, while the app's window stood still. Stick War took 38 to 49 seconds to its menu, 18 with OpenGL ES. gfxstream now uses its own CPU unpacker, which it already had: the menu comes after 20 seconds on Intel and 24 on NVIDIA. The unpacked copies stay in WsaClient while the game uses the textures, about 550 MB for Stick War. OpenGL ES is not affected (x64; ARM64 keeps Microsoft's GPU unpacker for now, as I cannot test it there).
- **Two settings that never applied** - the connection check now uses Microsoft's probe, the one Edge uses, and Android Files opens the shared storage with the Windows folders by default. Both were set from the start but were refused for a missing overlay name.

### 15.0.20261222 (2026-12-22)

With WSA-Next `0.5.5`. Needs WSA-Next `0.4.1` or newer; the NoGApps variant needs WSA-Next `0.5.5`, as older versions install the Google Play variant as before. The ARM64 preview has the same changes under the same number.

- **NoGApps variant** - the same release with Google-free `system_ext` and `product` disks, made from the Google Play ones at packaging: Google's apps, overlays, permissions and settings and the Play registration helper are gone, and AOSP's WebView 128 for both ABIs takes the place of Google's. ARM apps on x64 still run through `ndk_translation`. The space the removed apps leave behind is freed, so the disks pack small.
- **The Google Play variant is unchanged** - the same disks and kernel as `15.0.20261220.2`, only packaged again.

### 15.0.20261220.2 (2026-12-20)

With WSA-Next `0.5.4`. Needs WSA-Next `0.4.1` or newer; network recovery after sleep needs WSA-Next `0.5.4`. The ARM64 preview has the same changes under the same number.

- **Keep the mirrored network up** - with **Local network access** on, Android keeps its lease when WSA repeats an unchanged configuration after sleep. A hint from the Windows host retries DHCP only while Android is still waiting for an address. A real DNS change still replaces the old network so apps can reconnect.
- **Screen sharing consent is visible** - #253. The MediaProjection prompt now opens inside its Android task's window instead of leaving an empty System UI window. Android still asks for consent and applies its screen-capture policy.

### 15.0.20261220 (2026-12-20)

With WSA-Next `0.5.3`. Needs WSA-Next `0.4.1` or newer; links and text from Windows need WSA-Next `0.5.3`. The ARM64 preview has the same changes under the same number.

- **Android knows the PC's battery** - Android in WSA always had 100 %, full and plugged in. Microsoft's battery service reads the battery Hyper-V shows and then reports constants instead. Android now has the charge Windows shows and knows when the PC runs from its battery, so it and its apps hold back as they do on a phone: work that waits for a charger waits, and Android warns at 15 %. A PC without a battery stays plugged in and full. `frameworks/base` patch 0020.
- **Links and text from Windows** - Android's side of `share --text` in WSA-Next.
- **An app that starts right after another one closed no longer hangs or ends WSA** - the kernel gave a new app the graphics context number of the app that had just closed, while WSA's graphics host on Windows was still cleaning up after it. An app that uses Vulkan, as many games do, could then wait forever at its start, and closing it froze all of Android's graphics. Or WsaClient crashed and Android with it. Found with Counter Flame, the game from #238, started several times in a row. The numbers are not reused any more. Kernel patch 0006.

### 15.0.20261219 (2026-12-19)

With WSA-Next `0.5.2`. Needs WSA-Next `0.4.1` or newer; following Windows to another network needs WSA-Next `0.5.2`. The ARM64 preview has the same changes under the same number.

- **Local network access reaches the local network** - with that WSA setting on, Android could talk to the router and the Internet, but not to the other computers, printers and servers at home: WSA's network device answers for the router's address only. Android now reaches them through it, which works because Windows makes the connection itself. `packages/modules/Connectivity` patch 0003.
- **Android follows Windows to another network** - Android's side of the change in WSA-Next `0.5.2`: the DNS servers Windows uses replace the ones WSA remembers from its start, so names work again right after Windows changed networks.
- **Less chopped sound right after Android starts** - TikTok and other players that write sound through Java's `AudioTrack` and ask for the smallest buffer got 50 ms of it. In the first seconds after a cold start every core is busy, and the thread that writes the sound waits longer than that for locks other threads of the app hold (Android's runtime, the allocator, the ARM translator), so the sound broke off again and again. Such a player now gets 200 ms, and 500 ms after the first underrun. YouTube was never affected, it brings 500 ms itself. Games, calls, apps that ask for low latency and apps with 200 ms or more of their own keep what they had. `frameworks/av` patch 0005.
- **MediaProvider no longer floods the kernel log** - with Windows folders shared, MediaProvider asks `statfs` about `/sdcard/Windows` and `/sdcard/PC` about once a second while it scans, and SELinux denied and logged every call: 641 of the 770 denials in ten minutes on my PC. A file system mounted with `context=` carries a file type, not a file system type, so Android's general rule for `statfs` missed it; MediaProvider is allowed that one call on it now.

### 15.0.20261218 (2026-12-18)

With WSA-Next `0.5.0`. Needs WSA-Next `0.4.1` or newer; a bigger data disk needs WSA-Next `0.5.0`. The ARM64 preview gets the `/data` change under the same number; its video goes through Codec2 and never had the green frames.

- **/data grows to its disk** - discussion #129. Right after `/data` is mounted, `fs_mgr` grows the ext4 file system to the disk with `EXT4_IOC_RESIZE_FS`, online. WSA's file system has no reserved GDT blocks, so the kernel switches it to `meta_bg` on the first growth; tried from 128 GB to 256 GB and on to 2 TB with the data unchanged and `e2fsck` clean. Nothing happens while a checkpoint is pending. `/data` is also mounted with `noinit_itable`: space on the VHDX that was never written reads as zeros, and zeroing the new groups' inode tables would only fill the file on Windows, 4 GB for each 128 GB added. The manifest says `"growsData": true`, which is how WSA-Next knows.
- **Video in Unity games without green frames** - #205, reported by @maartix1. Stick War's menu video was green on Intel Arc: the decoder's frames reached the game as YV12, and a YV12 buffer the game had just imported read as zeros there. The frames are converted to RGBA with libyuv when the app's consumer takes any format or RGBA itself, as Unity's does, so every GPU gets an ordinary texture; a consumer that asked for YUV keeps YV12. The color matrix follows the stream, and Microsoft's decoder reports none, so it is BT.709 from 720p up and BT.601 below. Only x64 has the decoder this is for.

### 15.0.20261217 (2026-12-17)

With WSA-Next `0.4.9`. Needs WSA-Next `0.4.1` or newer; the mouse needs WSA-Next `0.4.8`. The ARM64 preview gets the same change under the same number.

- **A captured mouse is still a mouse** - #232. While an app has pointer capture, Android's `CursorInputMapper` gave the mouse only `SOURCE_MOUSE_RELATIVE`, so a game that counts mice with `InputDevice.supportsSource(SOURCE_MOUSE)` found none. Counter Flame does that: it switched to touch controls after three seconds and let the mouse go, then took it again a moment later, over and over. The mouse keeps `SOURCE_MOUSE | SOURCE_MOUSE_RELATIVE` now, from AOSP patch `frameworks/native/0010`; Android's pointer handling already counts both as a mouse. Tested live: the capture held for minutes, and the camera followed.

### 15.0.20261216.2 (2026-12-16)

With WSA-Next `0.4.8`. Needs WSA-Next `0.4.1` or newer; giving memory back and the mouse need WSA-Next `0.4.8`. The ARM64 preview gets the same changes under the same number.

- **Android gives unused memory back to Windows** - `wsa-elevated` listens on vsock port `WSMR` for WSA-Next: on its request it drops the clean file cache that no process maps and compacts memory, so the balloon driver can report whole free blocks to Hyper-V (WSA already turns on the cold discard hint; Android simply kept nothing free). Requests that queue up are answered once, and nothing happens before the end of the boot, when Android reads its apps back in anyway.
- **Android's own mouse for games that capture it** - #140. `wsa-touch` makes a relative mouse (`/dev/uinput`, `EV_REL`, five buttons, both wheels) while WSA-Next asks for it, and tells WSA-Next when an app has pointer capture: `NativeInputManager::setPointerCapture` sets `sys.wsa.mouse.capture` (AOSP patch `frameworks/base/0019`). The touch protocol is version 3; older WSA-Next versions keep working as before.

### 15.0.20261216 (2026-12-16)

With WSA-Next `0.4.7`. Needs WSA-Next `0.4.1` or newer. The ARM64 preview gets the same change under the same number.

- **A mouse drag scrolls lists again after a text field had the focus** - #131, found and first patched by @yutaplug (#220), tested by @yutaplug in #223. Once a text field had the focus, WSA's input bridge sent the left button as a mouse, and many lists don't scroll for a mouse drag (Instagram's song selector). A drag that starts away from text is a finger's again; over text it still selects, and right click, hover and the wheel stay as they were. AOSP patch `frameworks/base/0018`.

### 15.0.20261215.2 (2026-12-15)

With WSA-Next `0.4.6`. Needs WSA-Next `0.4.1` or newer.

- **Google apps updated** - the preinstalled Google apps are this month's Google Play versions: Chrome and Google WebView 159, Gmail, YouTube 21.49, Play services 26.49, the Play Store 55.0 and the Google app 17.82, so a new installation doesn't download them first.
- **ARM64 preview, `15.0.20261215`** - its Google apps come from Google's newest arm64-v8a image now: Chrome and WebView 154 (both stand-alone, so the separate Trichrome library is gone), YouTube 21.25, Gmail and the Google app 17.58. Play services and the Play Store are unchanged.

### 15.0.20261215 (2026-12-15, x64)

With WSA-Next `0.4.5`. Needs WSA-Next `0.4.1` or newer.

- **Hardware video keeps its full picture when its size changes** - #189, from the work of @gua835 on #186. A video whose size changed in the middle of the stream, or didn't match the size the app configured, was squeezed into part of the frame and the rest stayed green. The decoder was right; Microsoft's `WSACodecs.dll` on Windows kept the video processor's output aperture at the first size. The Windows part of the release now carries that DLL with the output following the decoder's display area. H.264, HEVC and VP9, up, down and rotated.
- **No more green video in Stick War** - #205, reported by @maartix1. Games that draw with Vulkan on WSA's Direct3D 12 driver (Dozen) and play their videos into a texture of their own got an empty green frame: the hardware decoder writes into a Direct3D 11 texture that never reached Vulkan. Such videos keep the hardware decoder and go through its linear output now; windows, protected video and OpenGL ES apps keep the native path. The green frames are gone; whether the loading-screen flicker in the report is gone too isn't confirmed yet, so please tell us in #205.

The ARM64 image is unchanged (it decodes video in Android, without `WSACodecs.dll`).

### 15.0.20261213.2 (2026-12-13, x64)

With WSA-Next `0.4.3`. Needs WSA-Next `0.4.1` or newer.

- **Blockman GO starts** - issue #188. The ARM64 translator no longer aborts while reading the previous native signal action. Its x86_64 restorer is not part of the ARM64 action; the handler and signal mask still pass through the existing conversion. ARM64 images are unchanged.

### 15.0.20261213 (2026-12-13, x64)

With WSA-Next `0.4.3`. Needs WSA-Next `0.4.1` or newer.

- **Hardware HEVC colour and picture size** - #186 and #187, reported and investigated by @gua835. The 32-bit WSA OMX decoder uses the allocator's native plane layout and reconfigures its output to the coded size without dropping the host decoder's state. The app, kernel and ARM64 image are unchanged.

### 15.0.20261212.3 (2026-12-12)

With WSA-Next `0.4.3`. Needs WSA-Next `0.4.1` or newer.

- **`frameworks/base` patch `0017`** - issue #184. `NativeLibraryHelper.copyNativeBinariesForSupportedAbi` now extracts native libraries whenever `ro.dalvik.vm.isa.<isa>` is set for the app's ABI, even if the APK sets `extractNativeLibs=false`. Fixes ARM-only React Native apps such as Memrise whose SoLoader expects libraries in `lib/arm64` on disk, across fresh installs and Play updates.
- **NFC HAL fixes** - `WsaNfc.cpp` re-opens its vsock listener on `Op::Open` if it dropped, and `NciController.cpp` reports ATQA `0x84` for 10-byte UIDs.

### 15.0.20261212.2 (2026-12-12)

With WSA-Next `0.4.1`. Needs WSA-Next `0.4.1` or newer.

- **Screen lock at Android's start** - discussion #172. After a start Android keeps the user locked until the PIN is entered and starts no app that isn't direct-boot aware, Microsoft's SystemApp included, and without it WSA shows no Android window. So in 0.4.0 WSA hung at "Starting Windows Subsystem for Android…". `wsa-elevated` now listens on vsock `WSLK`: at the end of the boot it tells WSA-Next whether Android is locked and with which kind of credential (no attempt spent), and checks what the user types in WSA-Next's Windows window with `cmd lock_settings verify`, so the usual attempt counting and lockouts apply. A wrong PIN never leaves Android.
- **WsaClient's heartbeat** - WsaClient ends a session after two minutes without a heartbeat from SystemApp, which can't come while the user is locked. `wsa-elevate-exec` tells WSA-Next when SystemApp is initialized after the unlock (`IWsaSystemApp.waitForInitialized`), and until then WSA-Next sets WsaClient's own `KGDBEnabled` switch, which makes it wait (only when it isn't set already).
- **SystemUI** - the user's unlock after a start ends Android's lock screen too (no second question), no unlock window is asked for while the user is still locked, and a burst of restored apps asks for the window once.
- **Unlock window** - the lockout countdown ticks every second and the input comes back when it ends.

### 15.0.20261211.3 (2026-12-11)

With WSA-Next `0.4.0`.

- **Secure lock screen** - `wsa_common.mk` declares `android.software.secure_lock_screen` (WSA 2407 didn't, so Android refused a PIN, password or pattern). Discussion #172.
- **Lock with Windows** - the fingerprint HAL publishes Windows' session state from the Hello bridge's new Session op as `sys.wsa.fingerprint.session` (readable by `system_server` and `platform_app`). SystemUI locks when Windows locks and when Android starts, and unlocks with Windows when Windows Hello is linked; otherwise its unlock window asks for the PIN.
- **frameworks/base 0016** - `KeyguardViewMediator` leaves like an occluded lock screen when there is no view root (WSA's apps are Windows windows). Before, the going-away animation waited 10 s for the window manager and then crashed SystemUI in `ScrimController`.

### 15.0.20261211.2 (2026-12-11)

With WSA-Next `0.3.9`.

- **NFC HAL** - `device/wsa/wsa_x86_64/nfc`: `android.hardware.nfc-service.wsa`, an AIDL `INfc` HAL in `system_ext` (SELinux domain `hal_nfc_wsa`), listens on vsock port `0x57534E46` (`WSNF`) and passes NCI 2.0 packets to the bridge in `WSA-Next.exe`, which plays the controller on top of a PC/SC reader. Android 15's NFC service from the `com.android.nfcservices` APEX runs on it unchanged; `android.hardware.nfc.xml` and `libnfc-nci.conf` come with the HAL. Discussion #115.
- **USB/IP import** - `device/wsa/wsa_x86_64/usb` and `usbip-modules`, from PR #157 by @sdy623: `wsa-usb` (domain `wsa_usb`, no capabilities) listens on vsock port `0x57535542` (`WSUB`), takes one 16-byte request from the host (CID 2 only) and hands the same stream to `vhci_hcd` through its `attach` file; from then on it is plain USB/IP between the kernel and the host. init loads `usbip-core.ko` and `vhci-hcd.ko` from `/system_ext/etc/usbip` in Android's `modprobe` domain at post-fs. The image declares `android.hardware.usb.host`.
- **Kernel 6.18.64.1, build 11** - `RANDOMIZE_KSTACK_OFFSET_DEFAULT` (PR #84 by @maartix1), `SLAB_FREELIST_HARDENED`, `SLAB_FREELIST_RANDOM` and `BPF_UNPRIV_DEFAULT_OFF` on; `USBIP_CORE` and `USBIP_VHCI_HCD` as modules (one controller, 8 ports, no exporter or gadget). The kernel, `kernelsu.ko` and both USB modules come from one build; `tools/build.sh` checks all four against the build's `SHA256SUMS`, and `package-release.sh` refuses a kernel and a `system_ext` from different builds. Hashes in `android/tools/kernel/README.md`.

### 15.0.20261211 (2026-12-11)

With WSA-Next `0.3.8`.

- **`GL_EXT_multisampled_render_to_texture` for Unity** - `frameworks/native` patch `0008`. Unity 6 URP antialiases only through this extension, and WSA's OpenGL ES driver lacks it, so every frame failed and the screen stayed black. libEGL now emulates it on OpenGL ES 3 drivers without it, in contexts first made current on a thread named `Unity*`, the same way ANGLE does on desktop GPUs: a multisample renderbuffer of the texture's size and format stands in for the texture, and a blit resolves it into the texture when the app binds another framebuffer, reads from it, attaches something else there, deletes the framebuffer, calls `glFinish` or switches context. `glInvalidateFramebuffer` and `glDiscardFramebufferEXT` skip the resolve, as on a tiled GPU. Other apps do not see the extension. `debug.wsa.msrtt=1` turns it on in every OpenGL ES 3 context, `0` nowhere.
- **ANGLE on Dozen** - `external/angle` patch `0001` turns on ANGLE's own emulation of the same extension when the Vulkan driver is Dozen, WSA's Vulkan for apps, for apps that run on Android's ANGLE.
- **ICU 75 for both ARM translators** - #164. The ARM64 translator's guest libraries come from Android 16 with ICU 76, Houdini carries Android 13's ICU 72, and Android 15's ICU data is 75, so ICU in ARM apps found no data and libraries that look for `_75` functions, like WCDB in TikTok, failed. Both translators now get ICU 75 libraries built from this tree; `external/icu` patch `0001` keeps the 32-bit ARM build free of `std::__libcpp_verbose_abort`, which Houdini's Android 13 libc++ does not have.
- **KernelSU-Next safety net on x64** - `wsa-kernelsu` holds the module off after two starts in a row that did not complete with it, as on ARM64 since `15.0.20261210.4`. Switching the mode again in WSA-Next lifts the hold. New here: a start Android shuts down on purpose does not count. WSA's stop, which WSA-Next uses for every restart of Android, ends in init through `sys.powerctl` even early in a start (`shutdown,_host_requested.`), and `wsa-kernelsu.rc` removes the count `on shutdown`; a crash of the VM never gets there. Before, two settings switched in a row restarted Android twice during one start and held KernelSU-Next off.

### 15.0.20261210.3 (2026-12-10)

With WSA-Next `0.3.7`.

- **KernelSU-Next mode** - the kernel carries patch `0005`, which exports what KernelSU-Next's module needs, to a module named `kernelsu` only. `kernelsu.ko` (KernelSU-Next v3.4.2 with three small patches: no indirect calls to functions without ENDBR64 under IBT, WSA's virtiofs, 9p and SMB host mounts are never unmounted for an app, and Android's init is found by its SELinux domain because in WSA it is not pid 1) is built in the same run as the kernel and sits unloaded in `system_ext` at `/system_ext/etc/kernelsu/kernelsu.ko`. `wsa-kernelsu` (debug builds) loads it at `post-fs-data`, before zygote, only when WSA-Next on Windows turned the mode on and handed over the official KernelSU-Next app; `ksud` comes from that app. `wsa-elevated` speaks op `KernelSuApk` and `Config` bits 2 and 6. The manifest names the KernelSU-Next release (`"kernelsu": { "tag": "v3.4.2", "version": 33355 }`), which is what makes WSA-Next offer the mode.
- Checked with modules on x64: meta-overlayfs 1.3.1, NeoZygisk 2.4 and Vector 2.2 load, ARM apps through the translator start under Zygisk, and Windows folders stay mounted in apps. None of them ship with WSA-Next.

### 15.0.20261210.2 (2026-12-10)

With WSA-Next `0.3.6`.

- **WePlay starts** - issue #147: translator patch 8. Shumei's `libsmsdk.so` resolves `NativeBridgeError` in the host's x86_64 `libnativebridge.so` and called it from ARM64 code (SIGSEGV about 2 s after start). A guest call into one of libnativebridge's zero-argument state queries (`NativeBridgeError`, `NativeBridgeAvailable`, `NativeBridgeInitialized`, `NativeBridgeGetVersion`) now runs on the host, with the result in x0 and a return to lr.
- **The network no longer drops after a while** - the Windows component carries a patched `wsldevicehost.dll` (`android/tools/patch-wsldevicehost.py`, SHA-256 checked before and after): the virtiofs `notify_corruption` callback, a `DebugBreak` in WSA's build, returns instead, so a FUSE request whose header cannot be read no longer ends the DllHost that also runs both virtio_net devices.
- **Bluetooth comes back on after the bridge reconnects** - the `no_bluetooth` restriction that follows the bridge turned Bluetooth off without changing the saved state, and nothing turned it back on when the bridge returned (every host restart). It now comes back on when `bluetooth_on` is 1.

### 15.0.20261210 (2026-12-10)

With WSA-Next `0.3.5`.

- **Google's answer after a refresh** - issues #148 and #136: `wsa-elevate-exec` has Play services check in with Google (`CHECKIN_NOW`), waits until `Checkin.xml` records both the check-in and its broadcast, and then reads `uncertified_status` and its expiry from Play services' `gservices.db` (read only, SQLite) and hands them to WSA-Next with the device ID.
- **Apps see at most 8 processors** - issue #146: new `libcore` patch 0001. `Runtime.availableProcessors()` gives apps (uid 10000 and up) at most 8, the system keeps the full count. Hago's thread pool threw at start on 16 threads.

### 15.0.20261209 (2026-12-09)

With WSA-Next `0.3.4`.

- **ARM64 apps with Go libraries start** - discussion #117: seventh Berberis patch in `libndk_translation.so`. When translated code opens `/proc/self/auxv`, it gets `/system/etc/auxv.arm64`, the ARM64 values `getauxval` already gives it, instead of the kernel's x86 `AT_HWCAP`. Go's CPU detection no longer reads `MIDR_EL1`, which the translator does not emulate.

### 15.0.20261208.2 (2026-12-08)

With WSA-Next `0.3.3`.

- **Firefox no longer flashes white after it starts** - issue #123: `frameworks/native` patch 0007 resolves core OpenGL ES names via `EXT`/`KHR` postfixes and returns zero from `gl_unimplemented`.
- **A click on an Android notification opens the app again** - issue #126: `WsaNotificationRedirectionHandler` sends activity `PendingIntent` clicks with `MODE_BACKGROUND_ACTIVITY_START_ALLOWED`.
- **App windows close at once**: `frameworks/base` patch 0015 re-checks the transition as soon as a pause timeout fires, and `WsaSystemUI` finishes closing windows immediately instead of waiting for busy apps.
- **Android uses the Windows proxy** - discussion #112: new `wsa-proxy` daemon over Hyper-V vsock (`WSPX`/`WSPD`) pairs with `WSA-Next.exe` to route Android traffic through Windows' HTTP proxy when enabled.
- **Soul Knight Prequel starts again** - issue #99: sixth Berberis patch in `libndk_translation.so` handles guest calls that return with a shifted stack pointer.
- **Register with Google Play after WSA-Next restarts**: `wsa-elevated` now re-sends the GSF device ID whenever the Windows host connects.

### 15.0.20261208 (2026-12-08)

With WSA-Next `0.3.2`. Its release notes were not kept separately: the Android side of that release (mouse clicks as Microsoft's virtual touch screen, #113; no media scan of shared Windows drives) is described under [0.3.2](#032-2026-12-08) above.

### 15.0.20261207.3 (2026-12-07)

With WSA-Next `0.3.0`.

- **Skipped leaking host AV1 decoder** - issue #101: `frameworks/av` `OmxInfoBuilder` now omits `OMX.android.latte.av1.decoder` for `video/av01`, preventing `WSACodecs.dll` and `av1decodermft_store.dll` from leaking sample queues and worker threads in `WsaClient.exe` until `E_OUTOFMEMORY`. Apps now decode AV1 via their own `dav1d` or Android 15's built-in `c2.android.av1-dav1d.decoder`, while H.264, HEVC, VP8 and VP9 remain hardware-accelerated through `OMX.android.latte.*`.

### 15.0.20261207.2 (2026-12-07)

With WSA-Next `0.3.0`.

- **`wsa-folders` 9P2000.L bridge over vsock** - discussion #90: mounts selected Windows drives and folders under `/sdcard/PC/<name>` with SELinux enforcing, backed by an unelevated Windows host process.
- **Automatic MediaStore scanning for `Z:`** - discussion #90: `wsa-smbd` watches `/data/media/0` during SMB traffic and notifies `StorageManagerService` over `/dev/socket/wsa_smbd` so files written or removed via `Z:` appear in Android apps immediately. `PC` and `Windows` are vetoed on the SMB share to prevent recursive mounts.
- **Single linker entry in `/proc/self/maps` under `ndk_translation`** - issue #94: fixes startup for ARM64 apps that expect a single `/system/bin/linker64` mapping, such as HoYoLAB CN.

### 15.0.20261207 (2026-12-07)

With WSA-Next `0.2.9`.

- ksmbd, the kernel's SMB server, and `wsa-smbd`, a small daemon that hands `/sdcard` to it when WSA-Next asks over vsock: Android's storage as a drive in Windows - discussion #90. A small kernel patch lets ksmbd find share paths inside the container WSA runs Android in.
- The kernel has the SMB client too, CIFS without SMB1.
- `ro.serialno` comes from WSA-Next and is different on every installation.
