# Stremio PS4

عميل غير رسمي لمنظومة Stremio على PS4، بواجهة أصلية مكتوبة بـ C++ وأدوات OpenOrbis.
المشروع غير تابع لشركة Stremio.

**الحالة: M0 (إثبات الجدوى) معتمدة على PS4 فعلي.** النتائج: [docs/M0-RESULTS.md](docs/M0-RESULTS.md).
التطبيق الحالي شاشة اختبارات، وليس مشغّل Stremio بعد.
طريقة التجربة على الجهاز: [docs/M0.md](docs/M0.md).

M0.2 (الشبكة وVideodec2): أُجيب عن أسئلتها على الجهاز. HLS عبر AvPlayer غير ممكن: [docs/M0.2.md](docs/M0.2.md).

M0.3 (محركنا الخاص: MP4 وHLS وMKV): قياسات 0.3.2 ناجحة على الجهاز عدا توقف قصير في HEVC من الشبكة، و0.3.3 تعالجه وتنتظر الجهاز. [docs/M0.3.md](docs/M0.3.md).
M0.4 (‏10 بت، المسارات، الترجمة، لوحة المفاتيح، stremio-core): نجحت القياسات على الجهاز، وينقص تأكيد العين والأذن. [docs/M0.4.md](docs/M0.4.md).
مقارنة مشاريع PS4 المفتوحة: [docs/PS4-HOMEBREW-RESEARCH-01.md](docs/PS4-HOMEBREW-RESEARCH-01.md).

## البناء (Linux)

المتطلبات: `git clang lld llvm cmake make go python3 ffmpeg nasm curl patch`

```bash
scripts/setup-toolchain.sh        # مرة واحدة، يثبّت الأدوات في .toolchain/
rustup target add x86_64-unknown-linux-musl   # مرة واحدة
scripts/build-ffmpeg.sh ps4 .toolchain/ffmpeg .toolchain   # مرة واحدة، نحو دقيقة
cmake -S . -B build-ps4 -DCMAKE_TOOLCHAIN_FILE=toolchain/ps4-openorbis.cmake
cmake --build build-ps4           # الناتج: build-ps4/Stremio-PS4.pkg
```

اختبارات الكمبيوتر (دون PS4 ودون الأدوات):

```bash
cmake -S . -B build-host && cmake --build build-host && ctest --test-dir build-host
```

لتشمل الاختبارات قراءة MP4 وHLS وMKV، شغّل قبلها
`scripts/build-ffmpeg.sh host .toolchain/ffmpeg-host`.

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

FFmpeg 7.1.1 (LGPL 2.1+، بلا أجزاء GPL، يُنزَّل عند البناء؛ تعديلنا الوحيد في `third_party/ffmpeg`
والرخصة داخل الحزمة)، nlohmann/json (MIT)، stb_truetype (public domain)، خط Gontserrat (OFL)،
وstremio-core (MIT)، وOpenOrbis PS4 Toolchain (GPL-3.0، يُنزَّل عند البناء ولا يُحفظ في المستودع).

ملاحظات الجدولة والخيوط على PS4 استفدناها من [ps4-kit](https://github.com/iHaiDeeZ/ps4-kit) (MIT)، دون نسخ كود منه.
