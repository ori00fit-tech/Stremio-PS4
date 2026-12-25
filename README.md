# Stremio PS4

عميل غير رسمي لمنظومة Stremio على PS4، بواجهة أصلية مكتوبة بـ C++ وأدوات OpenOrbis.
المشروع غير تابع لشركة Stremio.

**الحالة: M0 (إثبات الجدوى) معتمدة على PS4 فعلي.** النتائج: [docs/M0-RESULTS.md](docs/M0-RESULTS.md).
التطبيق الحالي شاشة اختبارات، وليس مشغّل Stremio بعد.
طريقة التجربة على الجهاز: [docs/M0.md](docs/M0.md).

M0.2 (الشبكة وVideodec2): أُجيب عن أسئلتها على الجهاز. HLS عبر AvPlayer غير ممكن: [docs/M0.2.md](docs/M0.2.md).

## البناء (Linux)

المتطلبات: `git clang lld llvm cmake make go python3 ffmpeg`

```bash
scripts/setup-toolchain.sh        # مرة واحدة، يثبّت الأدوات في .toolchain/
cmake -S . -B build-ps4 -DCMAKE_TOOLCHAIN_FILE=toolchain/ps4-openorbis.cmake
cmake --build build-ps4           # الناتج: build-ps4/Stremio-PS4.pkg
```

اختبارات الكمبيوتر (دون PS4 ودون الأدوات):

```bash
cmake -S . -B build-host && cmake --build build-host && ctest --test-dir build-host
```

## تنظيم الملفات

| المسار | المحتوى |
| --- | --- |
| `src/app` | نقطة البداية، شاشة M0، السجل |
| `src/ui` | الرسم والخطوط، والعرض عبر VideoOut |
| `src/input` | DualShock 4 |
| `src/network` | HTTPS |
| `src/stremio` | بروتوكول الإضافات (حالياً: Manifest) |
| `src/player` | المشغّل، ذاكرة الفيديو، تحويل الألوان |
| `packaging` | بناء `eboot.bin` وPKG |
| `scripts`، `toolchain` | تجهيز OpenOrbis وإعداد CMake |

الملفات المنتهية بـ `_ps4` تعتمد على الجهاز؛ كل ما عداها يُختبر على الكمبيوتر.

## مكونات خارجية

nlohmann/json (MIT)، stb_truetype (public domain)، خط Gontserrat (OFL)،
وOpenOrbis PS4 Toolchain (GPL-3.0، يُنزَّل عند البناء ولا يُحفظ في المستودع).
