#include "ui/words.h"

#include <atomic>
#include <cstring>
#include <iterator>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ui {
namespace {

std::atomic<int> chosen_language{0};  // 0: the console's, 1: English, 2: Arabic
std::atomic<bool> console_arabic{false};

#define RLM "\u200F"  // for lines that begin with something Latin

struct Entry { const char *english, *arabic; };
// {0} to {3} stand for something else, which is translated as well. Of several that fit
// the first one counts.
constexpr Entry kWords[] = {
    // Buttons and what they do
    {"Cross", "X"}, {"Circle", "الدائرة"}, {"Square", "المربع"}, {"Triangle", "المثلث"}, {"Options", "Options"},
    {"Left/Right", "يمين/يسار"},
    {"Open", "فتح"}, {"Back", "رجوع"}, {"Close", "إغلاق"}, {"Choose", "اختيار"}, {"Change", "تغيير"}, {"Remove", "إزالة"},
    {"Cancel", "إلغاء"}, {"Play", "تشغيل"}, {"Pause", "إيقاف مؤقت"}, {"Resume", "متابعة"}, {"Stop", "إنهاء"},
    {"Home", "الرئيسية"}, {"Search", "بحث"}, {"New search", "بحث جديد"}, {"Menu", "القائمة"}, {"Add", "إضافة"}, {"Put back", "إعادة"},
    {"Install", "تثبيت"}, {"Installing...", "جارٍ التثبيت..."}, {"Address", "العنوان"}, {"Look again", "بحث من جديد"},
    {"Exchange now", "مزامنة الآن"}, {"Sign in", "تسجيل الدخول"}, {"Sign out", "تسجيل الخروج"}, {"New code", "رمز جديد"},
    {"From the beginning", "من البداية"}, {"Continue from {0}", "متابعة من {0}"}, {"Season", "الموسم"},
    {"Into the library", "إضافة إلى المكتبة"}, {"Out of the library", "إزالة من المكتبة"}, {"Details", "التفاصيل"},
    {"Another source", "مصدر آخر"}, {"Trying another source...", "جارٍ تجربة مصدر آخر..."},
    {"This source is too slow for the film. R3: another source", "هذا المصدر أبطأ مما يحتاجه الفيلم. زر R3: مصدر آخر"},
    {"Changing the source", "تغيير المصدر"}, {"When the recommended one is too slow or stops, at the same place", "عندما يكون المصدر المقترح بطيئاً أو يتوقف، مع البقاء في الموضع نفسه"},
    {"By itself", "تلقائياً"}, {"Asks first", "بعد السؤال"},
    {"Did not start here", "لم يبدأ هنا"}, {"Too slow here", "كان بطيئاً هنا"}, {"Played well here", "عمل جيداً هنا"},
    {"Did not start here, {0}", "لم يبدأ هنا، {0}"}, {"Too slow here, {0}", "كان بطيئاً هنا، {0}"}, {"Played well here, {0}", "عمل جيداً هنا، {0}"},
    {"The times of the subtitles were adjusted to this release", "ضُبط توقيت الترجمة على هذه النسخة"},
    {"These subtitles may not fit this release. Triangle, then L1/R1 moves them", "قد لا يناسب توقيت الترجمة هذه النسخة. المثلث ثم L1/R1 لتحريكها"},
    {"Paused", "إيقاف مؤقت"},
    {"Machine translation", "ترجمة آلية"}, {"Machine translation from English", "ترجمة آلية من الإنجليزية"},
    {"Only without Arabic subtitles. Google sees the English lines and your internet address", "فقط عند غياب الترجمة العربية. ترى Google النص الإنجليزي وعنوانك على الإنترنت"},
    {"Only without Arabic subtitles. MyMemory sees the English lines and your internet address", "فقط عند غياب الترجمة العربية. ترى MyMemory النص الإنجليزي وعنوانك على الإنترنت"},
    {"On, with your key", "تعمل بمفتاحك"}, {"On, short episodes only", "تعمل للحلقات القصيرة فقط"}, {"Key or email", "المفتاح أو البريد"}, {"Remove the email", "حذف البريد"}, {"On, with your email", "تعمل ببريدك"},
    {"Only without Arabic subtitles. MyMemory sees the English lines, your email and your internet address", "فقط عند غياب الترجمة العربية. ترى MyMemory النص الإنجليزي وبريدك وعنوانك على الإنترنت"},
    {"Not this film", "ليس هذا الفيلم"}, {"This is much shorter than the film. R3: another source", "هذا المقطع أقصر بكثير من الفيلم. زر R3: مصدر آخر"},
    {"This is much shorter than the film", "هذا المقطع أقصر بكثير من الفيلم"},
    {"Remove the key", "حذف المفتاح"},
    {"Gemini key from aistudio.google.com, or an email for MyMemory", "مفتاح Gemini من aistudio.google.com، أو بريد لخدمة MyMemory"},
    {"Too long to translate without a key: see Settings. These are in English", "النص أطول من أن يُترجم دون مفتاح (انظر الإعدادات). المعروض الآن بالإنجليزية"},
    {"The free translations of today are used up", "انتهى الحد المجاني للترجمة اليوم"}, {"The translation service refuses", "رفضت خدمة الترجمة الطلب"},
    {"The key for the translation is not accepted", "مفتاح الترجمة غير مقبول"}, {"The translation service does not answer", "خدمة الترجمة لا ترد"},
    {"{0}. The rest is in English", "{0}. الباقي بالإنجليزية"}, {"{0}. These are in English", "{0}. المعروض الآن بالإنجليزية"},
    {"No subtitles in {0} were found. A machine translates the English ones", "لم توجد ترجمة باللغة {0}. تُترجم الإنجليزية آلياً"},
    {"Subtitles in {0}: {1}", "ترجمات باللغة {0}: {1}"}, {"Looking for subtitles...", "جارٍ البحث عن ترجمة..."},
    {"Not known whether there are subtitles: an add-on did not answer", "لا يُعرف هل توجد ترجمة: إضافة لم تُجب"},
    {"No Arabic subtitles. Short episodes are translated from English by machine, films need a key: see Settings", "لا توجد ترجمة عربية. تُترجم الحلقات القصيرة آلياً من الإنجليزية، والأفلام تحتاج مفتاحاً: انظر الإعدادات"},
    {"No Arabic subtitles. A machine translates the English ones", "لا توجد ترجمة عربية. تُترجم الإنجليزية آلياً"},
    {"No subtitles in {0}. There are English ones", "لا توجد ترجمة باللغة {0}. توجد ترجمة إنجليزية"},
    {"No subtitles in {0} were found. These are in {1}", "لم توجد ترجمة باللغة {0}. المعروضة الآن باللغة {1}"}, {"No subtitles in {0} were found", "لم توجد ترجمة باللغة {0}"},
    // The menu
    {"Library", "المكتبة"}, {"Watch history", "سجل المشاهدة"}, {"Add-ons", "الإضافات"}, {"Account", "الحساب"},
    {"Settings", "الإعدادات"}, {"Films from USB", "أفلام من USB"}, {"Load everything again", "تحميل كل شيء من جديد"},
    {"Test screens", "شاشات الاختبار"}, {"Close the application", "إغلاق التطبيق"},
    // Lists
    {"Films", "أفلام"}, {"Series", "مسلسلات"}, {"Channels", "قنوات"}, {"TV", "تلفزيون"},
    {"Continue watching", "متابعة المشاهدة"}, {"For you", "مقترح لك"}, {"From what you watched", "مما شاهدته"}, {"Watched", "شوهد"}, {"Popular", "الأكثر رواجاً"}, {"Featured", "مختارات"},
    {"New", "جديد"}, {"Top", "الأفضل"}, {"Last videos", "آخر الفيديوهات"}, {"next", "التالية"},
    {"{0}, next", RLM "{0}، التالية"}, {"{0}, {1} min left", RLM "{0}، بقي {1} د"}, {"{0} min left", "بقي {0} د"}, {"{0} min", "{0} دقيقة"},
    {"{0} Jan {1}", "{0} يناير {1}"}, {"{0} Feb {1}", "{0} فبراير {1}"}, {"{0} Mar {1}", "{0} مارس {1}"},
    {"{0} Apr {1}", "{0} أبريل {1}"}, {"{0} May {1}", "{0} مايو {1}"}, {"{0} Jun {1}", "{0} يونيو {1}"},
    {"{0} Jul {1}", "{0} يوليو {1}"}, {"{0} Aug {1}", "{0} أغسطس {1}"}, {"{0} Sep {1}", "{0} سبتمبر {1}"},
    {"{0} Oct {1}", "{0} أكتوبر {1}"}, {"{0} Nov {1}", "{0} نوفمبر {1}"}, {"{0} Dec {1}", "{0} ديسمبر {1}"},
    {"Loading...", "جارٍ التحميل..."}, {"Nothing found", "لا توجد نتائج"}, {"Could not be loaded", "تعذّر التحميل"},
    {"No answer from the internet, or this server is away", "لا رد من الإنترنت، أو أن هذا الخادم متوقف"},
    {"It is tried again by itself. Films from USB do not need the internet.", "تُعاد المحاولة تلقائياً. أفلام USB لا تحتاج إلى إنترنت."},
    {"Try again", "إعادة المحاولة"}, {"Ask the add-ons again", "سؤال الإضافات من جديد"}, {"Mark as seen", "وضع علامة شوهد"}, {"Not seen", "لم يُشاهد"},
    {"Cross again closes the application.", "زر X مرة أخرى يغلق التطبيق."},
    {"The last starts ended early. Kept pictures and lists were removed; your account and history are still there.", "انتهت المرات السابقة مبكراً. حُذفت الصور والقوائم المحفوظة، وبقي حسابك وسجلك."},
    {"Nothing yet. What you play is listed here, on this console only.", "لا شيء بعد. ما تشغّله يظهر هنا، على هذا الجهاز فقط."},
    {"Nothing yet. What you play is listed here.", "لا شيء بعد. ما تشغّله يظهر هنا."},
    {"Empty. Triangle on the page of a film or series puts it here.", "فارغة. زر المثلث في صفحة فيلم أو مسلسل يضيفه هنا."},
    // A title
    {"Streams", "المصادر"}, {"Sources", "المصادر"}, {"Sources: {0}", "المصادر: {0}"}, {"More like this", "أعمال مشابهة"}, {"With", "بطولة"}, {"It plays as soon as a source is found.", "يبدأ التشغيل فور العثور على مصدر."}, {"Still looking for sources...", "ما زال البحث عن مصادر جارياً..."},
    {"Season {0}", "الموسم {0}"}, {"season {0} of {1}", "الموسم {0} من {1}"}, {"Specials", "حلقات خاصة"}, {"Videos", "الفيديوهات"},
    {"{0} episodes", "عدد الحلقات: {0}"}, {"{0} episode", "عدد الحلقات: {0}"},
    {"None of these {0} can be played here", "لا يعمل هنا أي مصدر من {0}"},
    {"{0} of {1} can be played here", "يعمل هنا {0} من {1}"},
    {"no answer from {0} add-ons", "إضافات لم تُجب: {0}"}, {"no answer from {0}", "لا رد من {0}"},
    {"None of your add-ons has a stream for this title.", "لا مصدر لهذا العنوان في إضافاتك."},
    {"through your server", "عبر خادمك"}, {"torrent", "تورنت"}, {"Last time", "المرة الماضية"}, {"Recommended", "المقترح"},
    {"unknown quality", "الجودة غير معروفة"}, {"too large for this console", "أكبر مما يعرضه الجهاز"},
    {"{0}: this console cannot play it", RLM "{0}: لا يشغّله الجهاز"}, {"about {0} Mbit/s", "نحو {0} Mbit/s"},
    {"{0} sharing", "المشاركون: {0}"}, {"filmed in a cinema", "مصوَّر في السينما"},
    {"3D, the picture is there twice", RLM "3D، الصورة مكررة"},
    {"Dolby Vision, colours may be wrong", RLM "Dolby Vision، قد تختلف الألوان"},
    {"Cannot be played here: {0}", "لا يعمل هنا: {0}"}, {"needs special request headers", "يحتاج إلى طلبات خاصة"},
    {"address without encryption", "عنوان بلا تشفير"}, {"unknown kind of address", "نوع عنوان غير معروف"},
    {"opens another application", "يفتح تطبيقاً آخر"}, {"not supported yet", "غير مدعوم بعد"},
    {"There is no other source to suggest.", "لا مصدر آخر لاقتراحه."},
    {"It is in your library now.", "أُضيف إلى مكتبتك."},
    {"Triangle again takes it out of the library, and out of the history.", "المثلث مرة أخرى يزيله من المكتبة ومن السجل."},
    {"Square again takes {0} out of the library.", "المربع مرة أخرى يزيل {0} من المكتبة."},
    {"It is in your library: Square again removes it from both.", "هذا في مكتبتك: المربع مرة أخرى يزيله من المكتبة والسجل."},
    // One after the other
    {"Stopped. Cross plays the next episode.", "توقف الانتقال. زر X يشغّل الحلقة التالية."},
    {"The next film of this folder. Cross plays it.", "الفيلم التالي في هذا المجلد. زر X يشغّله."},
    {"Looking for the next episode...", "جارٍ البحث عن الحلقة التالية..."},
    {"Still watching? Cross plays the next episode.", "هل ما زلت تشاهد؟ زر X يشغّل الحلقة التالية."},
    {"The next episode. Cross plays it.", "الحلقة التالية. زر X يشغّلها."},
    {"The next episode does not have the same stream. Choose one.", "ليس للحلقة التالية المصدر نفسه. اختر مصدراً."},
    {"The next episode in {0}.   Cross: now.   Circle: stop.", "الحلقة التالية بعد {0}.   X: الآن.   الدائرة: إيقاف."},
    // Add-ons
    {"They bring the lists, the streams and the subtitles", "منها تأتي القوائم والمصادر والترجمات"},
    {"Add by address", "إضافة بالعنوان"},
    {"Type it with the keyboard of the console, a USB keyboard works too", "اكتبه بلوحة مفاتيح الجهاز، ولوحة USB تعمل أيضاً"},
    {"Add from the file addon.txt", "إضافة من الملف addon.txt"},
    {"For long addresses: put one into /data/stremio-ps4/addon.txt, for example with FTP", "للعناوين الطويلة: ضع العنوان في \u200E/data/stremio-ps4/addon.txt عبر FTP مثلاً"},
    {"Put the first add-ons back", "إعادة الإضافات الأولى"},
    {"Installs those that came with the application and were removed", "تثبيت ما جاء مع التطبيق ثم أُزيل"},
    {"Always installed", "مثبتة دائماً"}, {"lists", "قوائم"}, {"descriptions", "أوصاف"}, {"torrents", "تورنت"}, {"streams", "مصادر"},
    {"subtitles", "ترجمات"}, {"Add an add-on", "تثبيت إضافة"}, {"Asking...", "جارٍ السؤال..."},
    {"No add-on was found", "لم توجد إضافة"}, {"Has: {0}", "تقدّم: {0}"}, {"It is installed already.", "مثبتة من قبل."},
    {"It is made by others, and learns which titles you open. It goes into your account, on all devices.", "صنعها آخرون، وتعرف العناوين التي تفتحها. ستُضاف إلى حسابك على كل الأجهزة."},
    {"It is made by others, and learns which titles you open. Only install what you trust.", "صنعها آخرون، وتعرف العناوين التي تفتحها. ثبّت ما تثق به فقط."},
    {"It has to be configured first, on its website. Then add the address you get there.", "يجب ضبطها أولاً في موقعها، ثم أضف العنوان الذي تحصل عليه هناك."},
    {"{0} is installed.", "تم تثبيت {0}."},
    {"{0} is needed for the lists and cannot be removed.", "القوائم تحتاج إلى {0}، فلا يمكن إزالتها."},
    {"Square again removes {0} from your account, on all devices.", "المربع مرة أخرى يزيل {0} من حسابك على كل الأجهزة."},
    {"Square again removes {0}.", "المربع مرة أخرى يزيل {0}."},
    {"The add-ons of your account could not be read yet. Exchange in Account first.", "لم تُقرأ إضافات حسابك بعد. زامن أولاً من صفحة الحساب."},
    {"There is no address in {0}", "لا يوجد عنوان في {0}"}, {"Address of the add-on", "عنوان الإضافة"},
    {"Search films and series", "بحث عن أفلام ومسلسلات"}, {"Streaming server, like 192.168.1.5", "خادم التشغيل، مثل 192.168.1.5"},
    {"Only addresses with https can be used", "تُقبل عناوين https فقط"}, {"This is not the address of an add-on", "هذا ليس عنوان إضافة"},
    {"There is no add-on at this address", "لا توجد إضافة في هذا العنوان"}, {"There is something else at this address", "في هذا العنوان شيء آخر"},
    {"Without https only the number of a computer at home works, like 192.168.1.5", "بدون https يُقبل رقم حاسوب في المنزل فقط، مثل 192.168.1.5"},
    // The account
    {"Stremio account", "حساب Stremio"}, {"Not signed in", "لم تسجّل الدخول"}, {"Asking for a code...", "جارٍ طلب رمز..."},
    {"Confirmed. Signing in...", "تم التأكيد. جارٍ تسجيل الدخول..."}, {"Signed in.", "تم تسجيل الدخول."},
    {"{0} titles in the library", "عناوين في المكتبة: {0}"}, {"{0} title in the library", "عناوين في المكتبة: {0}"},
    {"Exchanging...", "جارٍ المزامنة..."},
    {"The library, the history and the add-ons are those of your account, and the same on your other devices. They are exchanged when the application starts.",
     "المكتبة والسجل والإضافات هي ما في حسابك، وهي نفسها على أجهزتك الأخرى. تتم مزامنتها عند تشغيل التطبيق."},
    {"Signing out takes them off this console and tells Stremio to forget its key. The history and add-ons from before you signed in come back.",
     "تسجيل الخروج يزيلها من هذا الجهاز ويطلب من Stremio إلغاء مفتاحه. ويعود السجل والإضافات التي كانت قبل تسجيل الدخول."},
    {"You do not type your password here. The console shows a code, and you confirm it on a phone or computer where you are signed in to Stremio.",
     "لا تكتب كلمة المرور هنا. يعرض الجهاز رمزاً، وتؤكده من هاتف أو حاسوب سجّلت فيه الدخول إلى Stremio."},
    {"The history and add-ons of this console make room for those of your account, until you sign out.", "يحل سجل حسابك وإضافاته محل ما في هذا الجهاز، إلى أن تسجّل الخروج."},
    {"The console talks to Stremio directly. The key it gets is kept in /data/stremio-ps4/core: do not share that folder.",
     "يتصل الجهاز بـ Stremio مباشرة. المفتاح الذي يحصل عليه محفوظ في \u200E/data/stremio-ps4/core: لا تشارك هذا المجلد."},
    {"Scan this with your phone, or open", "امسح هذا الرمز بهاتفك، أو افتح"}, {"and enter", "واكتب"},
    {"This page goes on by itself once you have confirmed. Whoever knows the code can use it: do not send photos of it.",
     "تنتقل هذه الصفحة وحدها بعد التأكيد. من يعرف الرمز يستطيع استخدامه: لا ترسل صوراً له."},
    {"The code is too old now. Cross asks for a new one.", "انتهت مدة الرمز. زر X يطلب رمزاً جديداً."},
    {"Square again signs out. What this console had before comes back.", "المربع مرة أخرى يسجّل الخروج. ويعود ما كان في هذا الجهاز من قبل."},
    {"Could not sign in. {0}", "تعذّر تسجيل الدخول. {0}"}, {"The last exchange failed. {0}", "فشلت المزامنة الأخيرة. {0}"},
    {"Stremio says: {0}", RLM "رد Stremio: {0}"}, {"Signed out here, but Stremio could not be told.", "تم الخروج هنا، لكن تعذّر إبلاغ Stremio."},
    {"Stremio has ended this session. Sign out, then in again.", "أنهى Stremio هذه الجلسة. سجّل الخروج ثم الدخول من جديد."},
    {"Not signed in: the history of this console could not be put aside.", "لم يتم الدخول: تعذّر حفظ سجل هذا الجهاز جانباً."},
    {"Up", "أعلى"}, {"Up/Down", "أعلى/أسفل"}, {"Chapter", "الفصل"}, {"Skip the opening", "تخطي المقدمة"}, {"Skip the recap", "تخطي ملخص ما سبق"}, {"Skip the credits", "تخطي الشارة"},
    {"Plays now", "يعمل الآن"}, {"6 lines", "6 أسطر"}, {"Go on with this one", "المتابعة بهذا"}, {"This source is not there any more.", "هذا المصدر لم يعد موجوداً."},
    // Settings
    {"Preferred quality", "الجودة المفضلة"}, {"The best that works", "أفضل ما يعمل"},
    {"Another one is taken when a title does not have it, or when it is too heavy for your line. This console shows at most 1080p",
     "تُؤخذ جودة أخرى إن لم تتوفر هذه، أو كانت أثقل من اتصالك. أقصى ما يعرضه هذا الجهاز 1080p"},
    {"Not recommended here: {0}", "غير منصوح به هنا: {0}"}, {"Not found: {0}", "غير متوفر: {0}"},
    {"Sound and playing", "الصوت والتشغيل"}, {"Sources", "المصادر"}, {"System", "النظام"},
    {"Language of the subtitles", "لغة الترجمة"}, {"Colour of the subtitles", "لون الترجمة"}, {"Yellow is easier to read over bright pictures", "الأصفر أسهل قراءة فوق الصور الفاتحة"},
    {"White", "أبيض"}, {"Yellow", "أصفر"}, {"Behind the subtitles", "خلفية الترجمة"}, {"A black box helps when the picture is restless", "الإطار الأسود يفيد عندما تكون الصورة مزدحمة"},
    {"Only a dark edge", "حافة داكنة فقط"}, {"A black box", "إطار أسود"}, {"Works only when the language of the subtitles is Arabic", "لا تعمل إلا عند اختيار العربية لغةً للترجمة"},
    {"Language of the sound", "لغة الصوت"}, {"Delay of the sound", "تأخير الصوت"},
    {"When lips and voices do not fit on your television: more if the sound comes too early, less if it comes too late", "عندما لا يطابق الصوت حركة الشفاه على تلفازك: زِد إن سبق الصوت الصورة، وأنقص إن تأخر عنها"},
    {"As the console", "كلغة الجهاز"}, {"Everything as at first", "إعادة الإعدادات الأصلية"},
    {"Puts all settings back. The streaming server, the key for the translation, your account, add-ons and history stay", "يعيد كل الإعدادات إلى أصلها. يبقى خادم التشغيل ومفتاح الترجمة وحسابك وإضافاتك وسجلك"},
    {"Cross again puts all settings back.", "زر X مرة أخرى يعيد كل الإعدادات إلى أصلها."}, {"All settings are as at first.", "عادت كل الإعدادات إلى أصلها."},
    {"Version", "النسخة"}, {"Your data stays in /data/stremio-ps4 when the application is deleted", "تبقى بياناتك في /data/stremio-ps4 عند حذف التطبيق"},
    {"Subtitles look like this", "هكذا تظهر الترجمة"}, {"Choose", "اختيار"}, {"List", "القائمة"}, {"Put back", "إعادة"}, {"Page", "القسم"},
    {"For every film, until you choose something else", "لكل الأفلام، إلى أن تختار غير ذلك"},
    {"As the console: English", "كلغة الجهاز: الإنجليزية"}, {"As the console: Arabic", "كلغة الجهاز: العربية"}, {"Language of the screens", "لغة الشاشات"}, {"Subtitles", "الترجمة"},
    {"Shown by themselves when there are any in this language", "تظهر وحدها إن وُجدت بهذه اللغة"}, {"Off", "إيقاف"}, {"On", "تشغيل"},
    {"Size of the subtitles", "حجم الترجمة"}, {"Also with Square in the menu of the player", "ويتغير أيضاً بالمربع في قائمة المشغّل"},
    {"Sound", "الصوت"}, {"Used when the film has it; Square changes it while playing", "إن وُجد في الفيلم؛ والمربع يغيّره أثناء التشغيل"},
    {"As it was made", "لغة الفيلم الأصلية"}, {"Next episode", "الحلقة التالية"},
    {"Ten seconds after the end, when it has the same stream", "بعد النهاية بعشر ثوانٍ، إن كان لها المصدر نفسه"},
    {"Plays by itself", "تعمل وحدها"}, {"Waits for Cross", "تنتظر زر X"}, {"Order of the streams", "ترتيب المصادر"},
    {"By what the add-ons say about them", "حسب ما تذكره الإضافات عنها"}, {"Best picture first", "أفضل صورة أولاً"},
    {"Smallest file first", "أصغر ملف أولاً"}, {"As the add-ons list them", "كما ترتبها الإضافات"},
    {"Torrents on this console", "التورنت على هذا الجهاز"},
    {"Without a computer. Those who share a film see your internet address", "بدون حاسوب. من يشاركون الفيلم يرون عنوانك على الإنترنت"},
    {"Not used while there is a streaming server", "لا يُستخدم ما دام هناك خادم تشغيل"}, {"Streaming server", "خادم التشغيل"},
    {"Motion of the screens", "حركة الشاشات"}, {"Gliding and fading. Without it everything is there at once", "انزلاق وتلاشٍ. من دونها يظهر كل شيء فوراً"},
    {"Stremio on your computer, in the same network: it plays torrents", "برنامج Stremio على حاسوبك في الشبكة نفسها: يشغّل التورنت"},
    {"None", "لا يوجد"}, {"ready", "جاهز"}, {"asking...", "جارٍ السؤال..."}, {"not ready", "غير جاهز"},
    {"This cannot be written: it is only for now.", "تعذّر الحفظ: التغيير لهذه المرة فقط."},
    {"No answer. Is Stremio open on the computer, and allowed in its firewall?", "لا رد. هل Stremio مفتوح على الحاسوب ومسموح به في جدار الحماية؟"},
    {"That is this console itself. Use the address of your computer", "هذا عنوان الجهاز نفسه. استخدم عنوان حاسوبك"},
    {"This is not an address. Example: 192.168.1.5", "هذا ليس عنواناً. مثال: 192.168.1.5"},
    {"/data cannot be written to: what you have here may go when the application is deleted", "تعذّرت الكتابة في \u200E/data: قد يضيع ما لديك هنا عند حذف التطبيق"},
    {"No folder can be written to: nothing is kept.", "تعذّرت الكتابة في أي مجلد: لن يُحفظ شيء."},
    {"The last run ended with an error. The report is in the log.", "انتهى التشغيل السابق بخطأ. التقرير في السجل."},
    // Films from USB
    {"Search the films", "بحث في الأفلام"}, {"In all folders of the disks", "في كل مجلدات الأقراص"}, {"All films", "كل الأفلام"}, {"Searching...", "جارٍ البحث..."}, {"Seen", "شوهد"},
    {"No film with these words was found.", "لم يُعثر على فيلم بهذه الكلمات."}, {"A word of the film's name, or nothing for all", "كلمة من اسم الفيلم، أو اتركه فارغاً لعرض الكل"},
    {"There are more films than can be listed. Look for a word of the name.", "الأفلام أكثر مما يتسع له العرض. ابحث بكلمة من الاسم."},
    {"USB disk {0}", "قرص USB رقم {0}"}, {"This console", "هذا الجهاز"}, {"Folder", "مجلد"}, {"Cannot be read", "تتعذّر قراءته"},
    {"left at {0} of {1}", "توقفت عند {0} من {1}"}, {"No USB disk with files was found.", "لا يوجد قرص USB فيه ملفات."},
    {"There is no film in this folder.", "لا يوجد فيلم في هذا المجلد."},
    {"Use exFAT or FAT32: the console does not read NTFS. Films can also be copied into /data/stremio-ps4/films, for example with FTP.",
     "استخدم exFAT أو FAT32، فالجهاز لا يقرأ NTFS. ويمكن نسخ الأفلام إلى \u200E/data/stremio-ps4/films عبر FTP مثلاً."},
    {"MKV, MP4, MOV and TS files are listed. The console cannot play AVI and WebM.", "تظهر ملفات MKV وMP4 وMOV وTS. لا يشغّل الجهاز AVI وWebM."},
    {"This folder cannot be read. Is the disk still there?", "تعذّرت قراءة المجلد. هل القرص ما زال موصولاً؟"},
    // The player
    {"Opening...", "جارٍ الفتح..."}, {"Sound: {0}", "الصوت: {0}"}, {"Subtitles: {0}", "الترجمة: {0}"}, {"Speed {0}", "السرعة {0}"},
    {"10 s", "10 ث"}, {"1 min", "دقيقة"}, {"none", "لا يوجد"}, {"off", "إيقاف"}, {"Asking the add-ons...", "جارٍ سؤال الإضافات..."},
    {"None for this film", "لا ترجمة لهذا الفيلم"}, {"Delay {0} s", "التأخير {0} ث"}, {"Size {0}%", "الحجم {0}%"},
    {"In the film: {0}", "في الفيلم: {0}"}, {"In the film", "في الفيلم"}, {"With the stream: {0}", "مع المصدر: {0}"},
    {"With the stream", "مع المصدر"}, {"Beside the film", "بجانب الفيلم"}, {"None in this film", "لا صوت في هذا الفيلم"},
    {"not supported", "غير مدعوم"}, {"surround", "محيطي"}, {"mono", "أحادي"}, {"stereo", "ستيريو"},
    {"Delay of the sound", "تأخير الصوت"}, {"0.02 s", "0.02 ث"}, {"0.2 s", "0.2 ث"}, {"{0} s", "{0} ث"},
    {"More when the sound is early, less when it is late. Kept for every film.", "زده إن سبق الصوتُ الصورة، وأنقصه إن تأخر. يُحفظ لكل الأفلام."},
    {"Loading subtitles...", "جارٍ تحميل الترجمة..."}, {"No thread for the subtitles", "تعذّر بدء تحميل الترجمة"}, {"no text in it", "لا نص في الملف"},
    {"container: {0}", "تعذّر فهم الملف: {0}"}, {"stream info: {0}", "تعذّر فهم محتوى الملف: {0}"}, {"reading: {0}", "تعذّرت القراءة: {0}"}, {"seeking: {0}", "تعذّر الانتقال: {0}"},
    {"opening takes too long", "طال فتح الفيلم"}, {"cannot start the reader thread", "تعذّر بدء قراءة الفيلم"}, {"cannot start the sound thread", "تعذّر بدء الصوت"},
    {"pictures larger than 1920x1088 are not supported", "الصورة أكبر من 1920x1088، ولا يدعمها الجهاز"},
    {"this kind of 10-bit or 4:4:4 video is not supported by the console", "لا يدعم الجهاز هذا النوع من فيديو 10 بت أو 4:4:4"},
    {"compressed picture too large", "حجم الصورة المضغوطة كبير جداً"}, {"frame outside our buffers", "خطأ في فك الصورة"}, {"no free frame buffer", "لا ذاكرة حرة لصورة جديدة"},
    {"the file cannot be read", "تعذّرت قراءة الملف"},
    {"The server is busy, trying again...", "الخادم مشغول، جارٍ إعادة المحاولة..."}, {"Waiting for the disk...", "بانتظار القرص..."},
    {"Waiting for the network...", "بانتظار الشبكة..."}, {"This stream cannot be played", "لا يمكن تشغيل هذا المصدر"},
    {"This file cannot be read. Is the disk still there?", "تعذّرت قراءة الملف. هل القرص ما زال موصولاً؟"},
    {"The file cannot be read any further. Is the disk still there?", "توقفت قراءة الملف. هل القرص ما زال موصولاً؟"},
    {"The address of this torrent is not understood", "عنوان هذا التورنت غير مفهوم"},
    {"The address leads to a page or a notice, not to a film. Try another stream", "العنوان يؤدي إلى صفحة أو إشعار، لا إلى فيلم. جرّب مصدراً آخر"},
    {"The server only sends the whole film at once, which cannot be played", "الخادم يرسل الفيلم دفعة واحدة فقط، ولا يمكن تشغيله هكذا"},
    {"Those who share it do not give it to you now. Try a stream that more people share", "من يشاركونه لا يرسلون لك الآن. جرّب مصدراً يشاركه عدد أكبر"},
    {"Your streaming server cannot be reached. Is Stremio open on the computer?", "تعذّر الوصول إلى خادمك. هل Stremio مفتوح على الحاسوب؟"},
    {"Your streaming server did not get the film. Try a stream that more people share", "لم يحصل خادمك على الفيلم. جرّب مصدراً يشاركه عدد أكبر"},
    {"Your streaming server has found nobody yet who shares it", "لم يجد خادمك أحداً يشاركه بعد"},
    {"Your streaming server gets it from {0} {1}, {2} MB a second", "خادمك يحمّله، المصادر: {0}، بسرعة {2} م.ب/ث"},
    // Torrents
    {"Looking for people who share it...", "جارٍ البحث عن مشاركين..."}, {"{0} {1} found, connecting...", "المشاركون: {0}، جارٍ الاتصال..."},
    {"Connected to {0} {1}, asking what is in it...", "المتصلون: {0}، جارٍ السؤال عن المحتوى..."},
    {"Connected to {0} {1}, nobody gives anything yet", "المتصلون: {0}، ولم يرسل أحد شيئاً بعد"},
    {"Nobody who shares it is connected now, trying again...", "لا أحد من المشاركين متصل الآن، جارٍ إعادة المحاولة..."},
    {"Nothing has arrived for {0} seconds. It goes on when the network is back.", "لم يصل شيء منذ {0} ثانية. يكمل عندما تعود الشبكة."},
    {"{0} person shares it with you, {1} MB a second; the film takes {2}", "المرسلون: {0}، بسرعة {1} م.ب/ث، والفيلم يحتاج {2}"},
    {"{0} people share it with you, {1} MB a second; the film takes {2}", "المرسلون: {0}، بسرعة {1} م.ب/ث، والفيلم يحتاج {2}"},
    {"{0} person shares it with you, {1} MB a second", "المرسلون: {0}، بسرعة {1} م.ب/ث"},
    {"{0} people share it with you, {1} MB a second", "المرسلون: {0}، بسرعة {1} م.ب/ث"},
    {"Nobody was found who shares this torrent", "لم يوجد من يشارك هذا التورنت"},
    {"None of those who share this torrent can be reached", "تعذّر الوصول إلى أي مشارك في هذا التورنت"},
    {"The description of the torrent is broken", "وصف التورنت تالف"}, {"No thread for the torrent", "تعذّر بدء التورنت"},
    {"The pieces of this torrent are too large for the memory", "قطع هذا التورنت أكبر من الذاكرة المتاحة"},
    {"There is no film in this torrent", "لا يوجد فيلم في هذا التورنت"}, {"There is not enough memory for this torrent", "الذاكرة لا تكفي لهذا التورنت"},
    {"This is a torrent of the new kind (v2), which cannot be played", "هذا تورنت من النوع الجديد (v2)، ولا يمكن تشغيله"},
    {"Those who share this torrent do not say what is in it", "المشاركون في هذا التورنت لا يذكرون محتواه"},
    // The network
    {"The server was not found: its name leads nowhere", "لم يوجد الخادم: اسمه لا يؤدي إلى شيء"}, {"The server cannot be reached", "تعذّر الوصول إلى الخادم"},
    {"The server did not answer in time", "تأخر رد الخادم"}, {"The server cannot prove who it is", "لا يستطيع الخادم إثبات هويته"},
    {"No secure connection to the server", "لا اتصال آمن بالخادم"}, {"The server refuses access", "الخادم يرفض الوصول"},
    {"The film is not there any more", "الفيلم لم يعد موجوداً"}, {"The server gets too many requests", "تصل إلى الخادم طلبات كثيرة"},
    {"The server is out of order", "الخادم معطّل"},
    // Languages
    {"Arabic", "العربية"}, {"English", "الإنجليزية"}, {"French", "الفرنسية"}, {"Spanish", "الإسبانية"}, {"German", "الألمانية"},
    {"Italian", "الإيطالية"}, {"Portuguese", "البرتغالية"}, {"Dutch", "الهولندية"}, {"Turkish", "التركية"}, {"Persian", "الفارسية"},
    {"Urdu", "الأردية"}, {"Hebrew", "العبرية"}, {"Russian", "الروسية"}, {"Ukrainian", "الأوكرانية"}, {"Polish", "البولندية"},
    {"Czech", "التشيكية"}, {"Swedish", "السويدية"}, {"Danish", "الدنماركية"}, {"Norwegian", "النرويجية"}, {"Finnish", "الفنلندية"},
    {"Greek", "اليونانية"}, {"Romanian", "الرومانية"}, {"Hungarian", "المجرية"}, {"Bulgarian", "البلغارية"}, {"Croatian", "الكرواتية"},
    {"Serbian", "الصربية"}, {"Japanese", "اليابانية"}, {"Korean", "الكورية"}, {"Chinese", "الصينية"}, {"Hindi", "الهندية"},
    {"Indonesian", "الإندونيسية"}, {"Vietnamese", "الفيتنامية"}, {"Thai", "التايلاندية"}, {"Malay", "الملايوية"}, {"Slovak", "السلوفاكية"},
    {"Slovenian", "السلوفينية"}, {"Bosnian", "البوسنية"}, {"Macedonian", "المقدونية"}, {"Albanian", "الألبانية"}, {"Estonian", "الإستونية"},
    {"Latvian", "اللاتفية"}, {"Lithuanian", "الليتوانية"}, {"Icelandic", "الآيسلندية"}, {"Catalan", "الكتالونية"}, {"Basque", "الباسكية"},
    {"Galician", "الجاليكية"}, {"Georgian", "الجورجية"}, {"Armenian", "الأرمينية"}, {"Azerbaijani", "الأذربيجانية"}, {"Kurdish", "الكردية"},
    {"Bengali", "البنغالية"}, {"Tamil", "التاميلية"}, {"Telugu", "التيلوغوية"}, {"Malayalam", "المالايالامية"}, {"Sinhala", "السنهالية"},
    {"Filipino", "الفلبينية"}, {"Chinese (traditional)", "الصينية التقليدية"}, {"Chinese and English", "الصينية والإنجليزية"}, {"Unknown", "غير معروفة"},
    // Kinds of films
    {"Action", "أكشن"}, {"Adventure", "مغامرة"}, {"Animation", "رسوم متحركة"}, {"Biography", "سيرة"}, {"Comedy", "كوميديا"}, {"Crime", "جريمة"},
    {"Documentary", "وثائقي"}, {"Drama", "دراما"}, {"Family", "عائلي"}, {"Fantasy", "خيال"}, {"History", "تاريخي"}, {"Horror", "رعب"},
    {"Music", "موسيقى"}, {"Musical", "موسيقي"}, {"Mystery", "غموض"}, {"Romance", "رومانسي"}, {"Sci-Fi", "خيال علمي"}, {"Short", "قصير"},
    {"Sport", "رياضة"}, {"Thriller", "إثارة"}, {"War", "حرب"}, {"Western", "غرب أمريكي"},
    // Looking through the lists
    {"Discover", "اكتشف"}, {"Type", "النوع"}, {"List", "القائمة"}, {"Genre", "التصنيف"}, {"Year", "السنة"}, {"Rating", "التقييم"}, {"Country", "البلد"}, {"Language", "اللغة"}, {"All", "الكل"},
    {"{0} so far", "حتى الآن: {0}"}, {"{0} title", "العناوين: {0}"}, {"{0} titles", "العناوين: {0}"}, {"Without filters", "دون تصفية"}, {"To the filters", "إلى التصفية"}, {"Something new", "بحث جديد"}, {"Write", "كتابة"}, {"Kinds of films", "تصنيفات"}, {"Square again takes it out of the library, and out of the history.", "المربع مرة أخرى يزيله من المكتبة ومن السجل."}, {"To the start", "إلى البداية"}, {"To the top", "إلى الأعلى"},
    {"Down looks further. Titles so far: {0}", "السهم الأسفل يواصل البحث. العناوين حتى الآن: {0}"},
    {"Reality-TV", "تلفزيون الواقع"}, {"Talk-Show", "برنامج حواري"}, {"Game-Show", "مسابقات"}, {"News", "أخبار"}, {"Film-Noir", "فيلم نوار"}, {"Adult", "للكبار"},
    // Where films are made
    {"United States", "الولايات المتحدة"}, {"United Kingdom", "بريطانيا"}, {"Canada", "كندا"}, {"France", "فرنسا"}, {"Germany", "ألمانيا"}, {"Italy", "إيطاليا"}, {"Spain", "إسبانيا"},
    {"Japan", "اليابان"}, {"South Korea", "كوريا الجنوبية"}, {"China", "الصين"}, {"Hong Kong", "هونغ كونغ"}, {"Taiwan", "تايوان"}, {"India", "الهند"}, {"Turkey", "تركيا"}, {"Iran", "إيران"},
    {"Egypt", "مصر"}, {"Morocco", "المغرب"}, {"Algeria", "الجزائر"}, {"Tunisia", "تونس"}, {"Lebanon", "لبنان"}, {"Syria", "سوريا"}, {"Jordan", "الأردن"}, {"Saudi Arabia", "السعودية"}, {"United Arab Emirates", "الإمارات"},
    {"Qatar", "قطر"}, {"Kuwait", "الكويت"}, {"Iraq", "العراق"}, {"Palestine", "فلسطين"}, {"Israel", "إسرائيل"}, {"Australia", "أستراليا"}, {"New Zealand", "نيوزيلندا"}, {"Ireland", "أيرلندا"}, {"Belgium", "بلجيكا"},
    {"Netherlands", "هولندا"}, {"Switzerland", "سويسرا"}, {"Austria", "النمسا"}, {"Sweden", "السويد"}, {"Norway", "النرويج"}, {"Denmark", "الدنمارك"}, {"Finland", "فنلندا"}, {"Iceland", "آيسلندا"}, {"Poland", "بولندا"},
    {"Czech Republic", "التشيك"}, {"Hungary", "المجر"}, {"Romania", "رومانيا"}, {"Bulgaria", "بلغاريا"}, {"Greece", "اليونان"}, {"Portugal", "البرتغال"}, {"Russia", "روسيا"}, {"Ukraine", "أوكرانيا"},
    {"Mexico", "المكسيك"}, {"Brazil", "البرازيل"}, {"Argentina", "الأرجنتين"}, {"Colombia", "كولومبيا"}, {"Chile", "تشيلي"}, {"Thailand", "تايلاند"}, {"Indonesia", "إندونيسيا"}, {"Philippines", "الفلبين"},
    {"Malaysia", "ماليزيا"}, {"Singapore", "سنغافورة"}, {"Vietnam", "فيتنام"}, {"South Africa", "جنوب أفريقيا"}, {"Nigeria", "نيجيريا"}, {"Pakistan", "باكستان"}, {"Malta", "مالطا"}, {"Luxembourg", "لوكسمبورغ"}, {"Serbia", "صربيا"}, {"Croatia", "كرواتيا"},
    // Last, for they fit much else
    {"{0} seen", "شوهد منها {0}"}, {"{0} of {1}", "{0} من {1}"},
};
#undef RLM

struct Words {
    std::unordered_map<std::string_view, const char*> whole;
    std::vector<Entry> with_places;
    Words() {
        for (const Entry& e : kWords) {
            if (std::strstr(e.english, "{0}")) with_places.push_back(e);
            else whole.emplace(e.english, e.arabic);
        }
    }
};

bool is_place(const char* p) { return p[0] == '{' && p[1] >= '0' && p[1] <= '3' && p[2] == '}'; }

// What stands in the places of `pattern`, each as short as possible.
bool fits(const char* pattern, const std::string& text, std::string (&found)[4]) {
    size_t at = 0;
    int open = -1;  // the place whose end is not known yet
    for (const char* p = pattern; *p || open >= 0;) {
        const char* end = p;
        while (*end && !is_place(end)) ++end;
        const std::string_view piece(p, static_cast<size_t>(end - p));
        size_t next;
        if (open < 0) next = text.compare(at, piece.size(), piece) == 0 ? at : std::string::npos;
        else if (*end) next = text.find(piece, at + 1);
        else next = text.size() > at + piece.size() ? text.size() - piece.size() : std::string::npos;
        if (next == std::string::npos || text.compare(next, piece.size(), piece) != 0) return false;
        if (open >= 0) found[open] = text.substr(at, next - at);
        at = next + piece.size();
        open = *end ? end[1] - '0' : -1;
        p = *end ? end + 3 : end;
    }
    return at == text.size();
}

}  // namespace

void set_language(const std::string& chosen) { chosen_language = chosen == "ar" ? 2 : chosen == "en" ? 1 : 0; }
void set_console_arabic(bool arabic) { console_arabic = arabic; }
bool arabic() { return chosen_language == 2 || (chosen_language == 0 && console_arabic); }

std::string tr(const std::string& english) {
    if (english.empty() || !arabic()) return english;
    static const Words words;
    if (const auto at = words.whole.find(english); at != words.whole.end()) return at->second;
    for (const Entry& e : words.with_places) {
        std::string found[4];
        if (!fits(e.english, english, found)) continue;
        std::string out;
        for (const char* p = e.arabic; *p;) {
            if (!is_place(p)) {
                out += *p++;
                continue;
            }
            out += isolated(tr(found[p[1] - '0']));
            p += 3;
        }
        return out;
    }
    return english;
}

std::string isolated(const std::string& text) {
    if (text.empty() || !arabic()) return text;
    for (const char c : text)
        if (const auto byte = static_cast<unsigned char>(c); byte >= 0xD6 && byte <= 0xDF) return text;  // the first of a letter from right to left
    return "\u200E" + text + "\u200E";
}

std::string comma() { return arabic() ? "\u200F، " : ", "; }
std::string dot() { return arabic() ? "\u200F   \u00b7   " : "   \u00b7   "; }
std::string line_start() { return arabic() ? "\u200F" : ""; }

}  // namespace ui
