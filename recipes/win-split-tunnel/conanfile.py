from conan import ConanFile
from conan.tools.layout import basic_layout
from conan.tools.files import download, copy
from conan.errors import ConanInvalidConfiguration

import os

class WinSplitTunnel(ConanFile):
    name = "win-split-tunnel"
    version = "1.3.1.0"
    settings = "os", "arch"

    @property
    def _arch(self):
        return {
            "x86_64": "x86_64",
            "armv8": "aarch64"
        }.get(str(self.settings.arch))

    @property
    def _target(self):
        return f"{self._arch}-pc-windows-msvc"

    def layout(self):
        basic_layout(self)

    def validate(self):
        if not str(self.settings.os).startswith("Windows"):
            raise ConanInvalidConfiguration(
                f"{self.name} v{self.version} supports only Windows"
            )

    def build(self):
        url = f"https://raw.githubusercontent.com/mullvad/mullvadvpn-app-binaries/aa4180585db14327669f7ebe1af7f7a2d17e15ba/{self._target}/split-tunnel"

        hashes = {
            "x86_64": {
                "cat": "e66e76ca48b8ff83e466c31504d8d310c49b7790676d12b6d4d7cc2eeaf0a2ba",
                "inf": "03f2d717ce829cad5a322f178b52ecd71587df35a42434b25aa67ba481f5c6a9",
                "pdb": "0c09009942bae0da802c31a2bbf6352d15b4bc463c4e874be2af31e343261e45",
                "sys": "b5c6d9a1c5b467dd82cb4fdb78aaa5314cb8df945088b4457d95d14c03061654",
            },
            "aarch64": {
                "cat": "ef71663bc46b6fdf731ac12ff13e303f762453c09d003625aca6dafd1813fe0c",
                "inf": "5ef04193cb43a250f6173833608144bc0cd758f7fc497ea86f81cb9df5dab4fd",
                "pdb": "098098045e65849b161af6fc8dd0f2f43ff5d7eb8ad0ad0788ea4dfc060878cc",
                "sys": "59308fd088a27fe86bc65a6036b065eca2816838230bf86c88ab07ec3dfd6757",
            },
        }
        for extension, sha256 in hashes[self._arch].items():
            filename = f"mullvad-split-tunnel.{extension}"
            download(self, f"{url}/{filename}", os.path.join("prebuilt", filename), sha256=sha256)

    def package(self):
        copy(self, "*", src="prebuilt", dst=os.path.join(self.package_folder, "bin"))

    def package_info(self):
        self.cpp_info.set_property("cmake_target_name", "mullvad::win-split-tunnel")
        self.cpp_info.set_property("cmake_extra_variables", {
            "WIN_SPLIT_TUNNEL_BIN": os.path.join(self.package_folder, "bin").replace("\\", "/")
        })
