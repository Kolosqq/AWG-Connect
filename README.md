# AWG-Connect

[Русский](README_RU.md) · **[Get the latest Windows x64 MSI](https://github.com/Kolosqq/AWG-Connect/releases/latest)**

A Windows fork of AmneziaVPN with positive split tunneling for AmneziaWG and WireGuard. Selected apps use the VPN. Other apps and system DNS connect directly.

- Select EXE files, folders including subfolders, or running processes. Selections are saved by executable path.
- Use **Windows applications** in the add menu to select installed packaged apps. AWG-Connect picks up their new folders after a Microsoft Store update while the VPN is connected.
- In **Via VPN → Popular applications**, ChatGPT and Codex are selected by default. The enabled preset also picks up new package folders while connected.
- Change split tunneling while connected. Confirm the change to save it and reconnect.
- Normal Kill Switch blocks selected apps after unexpected tunnel loss. Strict mode also blocks them after manual disconnect while the service is running.

Turn off site split tunneling and use IPv4 default AllowedIPs (`0.0.0.0/0`). An empty list sends all applications directly.

AWG-Connect is based on AmneziaVPN 5.1.1.10. If you have MSI 1.1.1 or 1.1.2, run the latest MSI once over your current installation to get the updater fix. Starting with MSI 1.1.3, use **Settings → About → Check for updates**. When switching from the old EXE installer, uninstall the old version before installing the MSI. AWG-Connect verifies updates using a detached signature. Windows may display an unknown publisher prompt during manual installation.

To return to an earlier release, save its installer from **Settings → About → Previous versions**. Back up your settings, uninstall the current version, then run the saved installer.

[Release notes and checksums](https://github.com/Kolosqq/AWG-Connect/releases/latest) · [Upstream AmneziaVPN](https://github.com/amnezia-vpn/amnezia-client) · [GPLv3](LICENSE)
