#pragma once
// Tags of DXIL shaders in the local corpus that use Wave intrinsics.
// scdxil on this console removes the device (0x887a0020) on some of these
// (proven for fdcbb54d/cddfc901 and 3270aab2); all are in the SM5.1
// catalogue, so the native path routes them there by default.
// Generated from wave1/cycles/*/newps/*.hlsl wave-op scan (180 refs).
namespace trt_one_s {
inline constexpr const char* kNativeWaveTags[] = {
  "01e7f948", "02a53a29", "046aec65", "0812c8e2", "0849fc90", "0a4c8cd0", "0b49928d", "0c16ba8b",
  "0c35c464", "0d785871", "0feb9e9d", "14530d8f", "14995c91", "19fdb1b7", "1aa7b75e", "1d5e7b93",
  "1e21b8a4", "1e731fa5", "1fb89e80", "1fe8802b", "23175153", "236b1ba3", "249a8e23", "25e57dcf",
  "26085a0e", "265a4bf0", "26edb850", "2842d34d", "297f66ef", "2c6d43bf", "2dab7f61", "2dbb2db0",
  "2f78ae9d", "30ace92c", "30d065a2", "3270aab2", "33c22110", "3418b5a1", "37bbf5ed", "382e40f6",
  "38b355d8", "391bba68", "3f2964e4", "4485f1d9", "451f1020", "45d0634d", "46e46573", "48c5d16b",
  "4a570fbe", "4ae8a2d2", "4aeecd3e", "4d59f49f", "4e7761cd", "4f55e078", "535d48a8", "5469ef2e",
  "548ee84d", "5866de28", "5c4a2e42", "5f14ded2", "6011177b", "6072fea4", "6168f39b", "61a12267",
  "6276c3e9", "62d2632a", "636fbfd2", "68bf2548", "68d212f2", "6907c37f", "6b52479b", "6bd53af0",
  "6cb28b43", "71399123", "7264f894", "72836c79", "73cdd214", "741dead2", "74bed3a4", "75f3d231",
  "7633ca60", "77f0a3a6", "7a16e020", "7ac3f095", "7df794b7", "7ebc4ea7", "7efac51c", "84703aec",
  "87ba82cc", "87fead26", "88725734", "88e54a5d", "8a87b77d", "8aac1425", "90039986", "976ce43f",
  "97a53025", "9a2e21d4", "9a2f6d4a", "9a4ed09f", "9bf47643", "9cfc807d", "9d46b845", "9e94e0df",
  "9f8ee430", "a004e8de", "a142ca33", "a3f6adc7", "a41ff253", "a51c453f", "a601e4c4", "aa1a7307",
  "ae50588c", "aea32a93", "aefbfd71", "af6f85bc", "b1555f08", "b17c3618", "b2e4156f", "b3020be1",
  "b49fa916", "b4c64b28", "b5c2bf2d", "b74a2aea", "b83508d8", "b8a6f311", "b904b0f4", "b9bb95c3",
  "bdd60251", "c5d15207", "c66f313d", "c7fbd248", "c8dcea76", "c9bb1203", "ca985207", "cb4658b9",
  "cc4fc7af", "cddfc901", "cdf10e0e", "cf44c188", "d622c66a", "d7dd2579", "d88ccc98", "d8aa85f5",
  "d9c672b3", "dad592b7", "dd36cdce", "de913b7f", "de976bc5", "e14283fb", "e2998c4b", "e2d0f6ed",
  "e45206a8", "e465aa78", "e6984afc", "e8f6caf9", "eba7702b", "ec4089d0", "ee32fa08", "ef76b7f3",
  "f038ad35", "f2251f18", "f383501e", "f4300026", "f4f43fb2", "f4fd8982", "f5a60c4b", "f6b69214",
  "f7bd8e07", "f993afb7", "fa9b4e9d", "fb46fb96", "fb5533d5", "fdcbb54d", "fe4bac6c", "fe5a49d8",
  "fec6955c", "fee24dca", "ffb5c04e", "ffd14869",
};
inline constexpr unsigned kNativeWaveTagCount =
    static_cast<unsigned>(sizeof(kNativeWaveTags) / sizeof(kNativeWaveTags[0]));
}  // namespace trt_one_s
