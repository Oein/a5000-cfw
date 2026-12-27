// The supplicant's network list in the im.elf-free host (docs/RE/menu/0020 s3).
#pragma once
namespace a5kinproc {
void wifiFilesPrepare();        // before the camera starts Wi-Fi
void wifiFilesReset();          // after a reset of the network settings: no access points, here and on the card
void wifiFilesSave();           // after it: keeps the list on the card
}
