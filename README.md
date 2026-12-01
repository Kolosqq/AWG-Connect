# AWG-Connect

[Русский](README_RU.md) · **[Download 1.1.11 MSI for Windows x64](https://github.com/Kolosqq/AWG-Connect/releases/download/v1.1.11/AWG-Connect_1.1.11_windows_x64.msi)**

A Windows fork of AmneziaVPN with positive split tunneling for AmneziaWG and WireGuard. Selected apps use the VPN. Other apps and system DNS connect directly.

- Select EXE files, folders including subfolders, or running processes. Selections are saved by executable path.
- Use **Windows applications** in the add menu to select installed packaged apps. AWG-Connect finds their current folders when you connect, even after a package update.
- In **Via VPN → Popular applications**, ChatGPT and Codex are selected by default. AWG-Connect follows Microsoft Store package updates automatically.
- Change split tunneling while connected. Confirm the change to save it and reconnect.
- Normal Kill Switch blocks selected apps after unexpected tunnel loss. Strict mode also blocks them after manual disconnect while the service is running.

Turn off site split tunneling and use IPv4 default AllowedIPs (`0.0.0.0/0`). An empty list sends all applications directly.

Release 1.1.11 is based on AmneziaVPN 5.1.0.6. If you have MSI 1.1.1 or 1.1.2, run the 1.1.11 MSI once over your current installation to get the updater fix. Starting with MSI 1.1.3, use **Settings → About → Check for updates**. When switching from the old EXE installer, uninstall the old version before installing the MSI. AWG-Connect verifies updates using a detached signature. Windows may display an unknown publisher prompt during manual installation.

To return to an earlier release, save its installer from **Settings → About → Previous versions**. Back up your settings, uninstall the current version, then run the saved installer.

[Release notes and checksum](https://github.com/Kolosqq/AWG-Connect/releases/tag/v1.1.11) · [Upstream AmneziaVPN](https://github.com/amnezia-vpn/amnezia-client) · [GPLv3](LICENSE)
