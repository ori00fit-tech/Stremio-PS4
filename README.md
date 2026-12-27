# Stremio PS4

عميل غير رسمي لمنظومة Stremio على PS4، بواجهة أصلية مكتوبة بـ C++ وأدوات OpenOrbis.
المشروع غير تابع لشركة Stremio.

**الحالة: المرحلة 2 (واجهة التلفاز مع stremio-core). 0.5.3 تعمل على الجهاز. النسخة 1.4.5 تشغّل مصادر التورنت من داخل الجهاز (Settings ← Torrents on this console)، ومعها ثلاثة اختبارات لمحرك التورنت واختباران لخادم محلي داخل الجهاز (docs/LOCAL-SERVER.md). و1.4.0 تتصل بخادم Stremio (streaming server) على كمبيوتر المستخدم. و1.3.1 تفتح بث HLS مهما كان رابطه، وتشرح سبب الفشل. و1.3.0 للمشغل: تأخير الصوت، وترجمة DVD ‏(VobSub)، وترتيب المصادر، وتحمّل الملفات التالفة. وهذا فوق ما أُضيف من قبل: لوحة أرقام التشغيل والموضع كل 30 ثانية (1.2.1)، الترجمات الصورية PGS ‏(1.2.0)، سجل المشاهدة (0.6.0) وترجمات الإضافات (0.7.0) وإدارة الإضافات والإعدادات (0.8.0) والمفضلة وحساب Stremio (0.9.0) والسرعة والاستقرار (1.0.0) والحلقة التالية وألوان HDR ‏(1.1.0). تسجيل الدخول والإضافات تعمل على الجهاز (1.3.0)، وتشغيل الفيديو بعد 0.5.3 ينتظر التجربة:**
[docs/PHASE-2.md](docs/PHASE-2.md).

المراحل السابقة: M0 (إثبات الجدوى) معتمدة على PS4 فعلي، [النتائج](docs/M0-RESULTS.md) و[طريقة التجربة](docs/M0.md).
[M0.2](docs/M0.2.md) الشبكة وVideodec2، [M0.3](docs/M0.3.md) محركنا الخاص،
[M0.4](docs/M0.4.md) 10 بت والمسارات والترجمة ولوحة المفاتيح.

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

لرؤية الشاشات على الكمبيوتر مع الشبكة الحقيقية (يكتب صوراً بصيغة PPM):

```bash
cmake --build build-host --target simulator
build-host/simulator <folder> wait shot=home cross wait shot=film
```

## تنظيم الملفات

| المسار | المحتوى |
| --- | --- |
| `core` | stremio-core وربطه بالتطبيق (Rust) |
| `addon` | إضافة Stremio ثابتة فيها أفلام مفتوحة |
| `src/app` | نقطة البداية، الشاشات، المشغّل، شاشات الاختبار، السجل |
| `src/ui` | الرسم والخطوط والعربية والصور، والعرض عبر VideoOut |
| `src/input` | DualShock 4 |
| `src/network` | HTTPS، والتخزين على القرص |
| `src/platform` | الخيوط والملفات، وما يحتاجه Rust على PS4 |
| `src/stremio` | الصلة بين stremio-core والشاشات |
| `src/player` | المشغّل، ذاكرة الفيديو، تحويل الألوان |
| `packaging` | بناء `eboot.bin` وPKG |
| `scripts`، `toolchain` | تجهيز OpenOrbis وإعداد CMake |

الملفات المنتهية بـ `_ps4` تعتمد على الجهاز؛ كل ما عداها يُختبر على الكمبيوتر.

## مكونات خارجية

FFmpeg 7.1.1 (LGPL 2.1+، بلا أجزاء GPL، يُنزَّل عند البناء؛ تعديلنا الوحيد في `third_party/ffmpeg`
والرخصة داخل الحزمة)، nlohmann/json (MIT)، stb_truetype وstb_image (public domain)،
libwebp 1.5.0 (BSD، قارئ الصور فقط)، خط Gontserrat (OFL)، خط DejaVu Sans (رخصة Bitstream Vera)،
وstremio-core (MIT)، وOpenOrbis PS4 Toolchain (GPL-3.0، يُنزَّل عند البناء ولا يُحفظ في المستودع).

ملاحظات الجدولة والخيوط على PS4 استفدناها من [ps4-kit](https://github.com/iHaiDeeZ/ps4-kit) (MIT)، دون نسخ كود منه.
