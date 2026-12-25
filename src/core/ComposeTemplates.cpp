// The beginnings of new documents, and the description of the signs for programs that write documents through Yeria.
#include <QDate>
#include <QLocale>
#include "core/Compose.h"

#include <QCoreApplication>

namespace yeria::compose {

namespace {

const char* const kHelp = R"TXT(A document is a plain text (UTF-8) with a few signs. Yeria typesets it into a PDF; the text is kept inside the PDF, so it can be opened and written on.

SETTINGS, at the top, one in a line ("name: value"), between two lines of ---
title, author, subject, keywords; lang: he | en | ru ...; page: A4 | A5 | B5 | LETTER | 170x240 (mm); margins: 22 20 22 20 (mm: top right bottom left)
font: David; size: 12; leading: 1.45; justify: yes; heading-font; heading-align: center; heading1-size; accent: #1f4e9e; space: 6 (points between paragraphs); indent: 5 (mm, first lines)
columns: 2; column-gap: 8; header-right, header-center, header-left, footer-right, footer-center, footer-left: words with {page} {pages} {title} {chapter}; header-rule: yes; first-header: yes
numbers: א (page numbers in Hebrew letters); notes: א (footnotes marked with letters); note-font; note-size; frame: line | double; chapter-break: yes; heading-rule: yes

THE TEXT. An empty line separates paragraphs.
# heading   ## smaller   ### smaller      # heading {id=x break rule=no quiet}
[toc] the contents      ---page--- a new page      --- a line      [space 10mm]      [columns 2] ... [columns 1]
{align=center size=20 color=#aa0000 font="David" b i keep fill=#eeeeee before=6 after=6 indent=0 leading=1.3}   on a line of its own: for the paragraph, list item, table or line after it
- item      1. item      א. item      two spaces before it: inside the one above
**bold**   *italic*   __underlined__   $V_{REF} = 2.5 V$ a formula   ^[a footnote]   [words](#heading or https://address)   \ at the end of a line: a new line
{size=16 color=#aa0000 font="Arial" b}words{/}      \* \$ \{ the sign itself

TABLES
{widths="3 5 2" caption="..." size=10 border=all|rows|outer|none height=8mm head-fill=#1f4e9e zebra=no whole}
| head | head |
|---|:-:|          (:-: centred, --: at the end of the line; without this line there is no head)
| cell | {:cols=2 rows=2 fill=#eeeeee align=center b valign=top height=20mm ruled=5} cell |

FORMULAS: $$ V_{TH} = V_{CC} \cdot \frac{R_2}{R_1 + R_2} $$   words: \frac{a}{b} \sqrt{a} _{low} ^{high} \text{..} \cdot \times \approx \le \ge \ne \pm \infty \pi \Omega \mu \Delta \alpha \beta \theta \omega \sum \parallel \rightarrow \quad
PICTURES: ![caption](file.png){width=12cm alt="what is seen in it"}
PARTS: ::: tip | warn | calc | frame | center | small  title      ...      :::

FORMS: {field name="First name" w=40mm} (w=* or nothing: to the end of the line)   {check name="I agree"}   {digits name="ID" n=9}   {line w=40mm} to write on by hand
in a table: {cell name="Phone"} the whole cell is a field ({cell name=".." lines} several lines; {:digits=9} a box for each digit)

DRAWINGS: circuits, logic gates and graphs, one command in a line, in points from the top left
```draw {caption="..." alt="..." width=12cm}
size W H
color blue | red | green | orange | grey | ink | #rrggbb
line x y x y ... [w=1.8] [dash]      arrow x y x y [both]      rect x y w h [fill=#..] [r=6]      circle x y r [fill=..]      dot x y      curve x y x y ...
text x y [l|m|r] [size=13] [bold] [math] words
resistor x y length [h] [left] [name=R_1] [value=10 kΩ]      capacitor x y length [left] [name=C] [value=..]      diode x y length [up] [led] [zener]
ground x y      supply x y [words]      terminal x y [r] words      battery x y length      source x y [words]
comparator x y size [minus-on-top]      npn | pnp | nmos | pmos x y [words]      and | or | not | xor | nand | nor x y size      block x y w h words
plot x y w h x0 x1 y0 y1      begins a graph; then, in the quantities of its axes:
axes X | Y      xticks 0 5=five 10      yticks ...      curve sin(2*pi*x) [from=] [to=] [w=] [dash]      points x,y x,y ...
level y [words]      vline x      band y0 y1 #colour      label x y [l|m|r] words      mark x y
```
)TXT";

struct Source {
    const char *id, *language, *name, *text;
};

const Source kTemplates[] = {
    {"blank", "he", "מסמך ריק", R"TXT(---
lang: he
page: A4
margins: 25 22 25 22
font: David
size: 12
justify: yes
footer-center: {page}
---
)TXT"},

    {"letter", "he", "מכתב", R"TXT(---
title: מכתב
lang: he
page: A4
margins: 25 25 25 25
font: David
size: 13
justify: yes
---
{align=center size=20 b after=0}
שם המשרד או השולח

{align=center size=11 color=#5b6875}
רחוב ומספר, עיר | טלפון 03-0000000 | mail@example.com

---

{align=end}
%TODAY%

לכבוד\
**שם הנמען**\
כתובת

שלום רב,

{align=center b size=14 before=8 after=8}
__הנדון: על מה המכתב__

כאן כותבים את תוכן המכתב. אפשר ללחוץ על כל שורה בדף ולכתוב במקומה את המילים שלכם.

1. הסעיף הראשון.
2. הסעיף השני.

לתשובתכם אודה.

[space 10mm]

{align=end}
בכבוד רב,\
\
שם החותם
)TXT"},

    {"report", "he", "דוח או עבודה, עם תוכן עניינים", R"TXT(---
title: שם העבודה
author:
lang: he
page: A4
margins: 25 22 22 22
font: David
size: 12
leading: 1.5
justify: yes
heading-rule: yes
accent: #1f4e9e
header-right: {title}
header-left: {chapter}
footer-center: {page}
---
[space 60mm]

{align=center size=34 b color=#1f4e9e}
שם העבודה

{align=center size=16}
כותרת משנה

{align=center color=#5b6875}
שם הכותב | תשפ"ז

---page---

# תוכן העניינים {quiet}

[toc]

---page---

# מבוא

כאן מתחילים. מילה **מודגשת**, מילה __בקו תחתון__, והערה בתחתית העמוד^[כך כותבים הערה. המספר שלה נקבע לבד.].

## טבלה

{caption="דוגמה לטבלה" widths="3 2 2" line=#000000 thick=0.5 zebra=no head-fill=#ececec head-color=#000000}
| הנושא | השנה | הסכום |
|---|:-:|:-:|
| הכנסות | 2026 | 1,200 |
| הוצאות | 2026 | 950 |

## גרף

```draw {caption="דוגמה לגרף" alt="קו שעולה משמאל לימין" width=11cm}
size 420 230
plot 50 20 330 160 0 12 0 100
axes חודש | אחוז
xticks 0 3 6 9 12
yticks 0 25 50 75 100
color blue
points 0,12 2,20 4,38 6,45 8,63 10,78 12,90
```

::: tip כדאי לדעת
תיבה כזאת מושכת את העין. אפשר גם warn לאזהרה.
:::

# סיכום

כאן מסכמים.
)TXT"},

    {"contract", "he", "הסכם או חוזה, עם סעיפים ממוספרים", R"TXT(---
title: הסכם
lang: he
page: A4
margins: 22 23 24 23
font: David
size: 12
leading: 1.42
justify: yes
accent: #000000
heading1-size: 13.5
clauses: yes
footer-right: עמוד {page} מתוך {pages}
footer-left: ראשי תיבות: {line w=14mm} {line w=14mm}
first-header: yes
---
{align=center size=24 b after=2}
הסכם

{align=center after=14}
שנערך ונחתם ב[מקום] ביום [תאריך]

**בין:** [שם הצד הראשון], ח"פ או ת"ז [מספר], מ[כתובת] (להלן: "**המזמין**")

{align=end}
מצד אחד

**לבין:** [שם הצד השני], ח"פ או ת"ז [מספר], מ[כתובת] (להלן: "**הספק**")

{align=end}
מצד שני

**הואיל** והמזמין מעוניין ב[מה מזמינים];

**והואיל** והספק מצהיר שיש לו היכולת והניסיון לספק זאת;

{align=center b before=8 after=8}
לפיכך הוסכם בין הצדדים כדלקמן:

# מבוא

1. המבוא והנספחים הם חלק מהסכם זה.
2. כותרות הסעיפים נועדו לנוחות בלבד, ולא ישמשו לפרשנותו.

# התחייבויות הספק

1. הספק יספק למזמין [מה] עד יום [תאריך].
2. הספק יודיע למזמין על כל עיכוב מיד כשייוודע לו עליו.

# התמורה {id=price}

1. המזמין ישלם לספק סך של [סכום] ש"ח בתוספת מע"מ כדין.
2. התשלום ייעשה בתוך 30 יום מיום קבלת חשבונית.

# סיום ההסכם

1. כל צד רשאי לסיים הסכם זה בהודעה בכתב של 30 יום מראש.
2. סיום ההסכם לא יפטור את המזמין מתשלום לפי סעיף [[price]] על מה שכבר סופק.

# כללי

1. כל שינוי בהסכם זה ייעשה בכתב ובחתימת שני הצדדים.
2. סמכות השיפוט הבלעדית תהיה לבתי המשפט ב[עיר].

{align=center b before=12 after=44 keep}
ולראיה באו הצדדים על החתום:

{border=none size=12 whole}
| {:align=center}{line w=55mm} | {:align=center}{line w=55mm} |
| {:align=center}**המזמין** | {:align=center}**הספק** |
)TXT"},

    {"book", "he", "דברי תורה, עימוד של ספר", R"TXT(---
title: שם הקונטרס
lang: he
page: 170x240
margins: 24 20 24 20
font: FrankRuehl
size: 13
leading: 1.42
space: 5
indent: 5
justify: yes
heading-align: center
heading1-size: 19
accent: #3a2413
header-center: {title}
header-rule: yes
footer-center: {page}
numbers: א
notes: א
note-size: 10
column-gap: 7
---
[space 40mm]

{align=center size=13 color=#6b5a48}
בסייעתא דשמיא

{align=center size=38 b color=#3a2413}
שם הקונטרס

{align=center size=15}
על מה הוא

{width=30mm thick=1.6}
---

---page---

# פתיחה

{size=17}מילה{/} ראשונה גדולה, כמו בספרים. וכאן ממשיכים את הדברים^[רש"י, שם. האותיות של ההערות מסודרות לבד.].

::: frame
"כאן מביאים את לשון המקור".
:::

ויש לשאול:

א. שאלה ראשונה.
ב. שאלה שנייה.

---page---

# מקורות

[columns 2]

{b align=center indent=0 keep}
מקור ראשון

{indent=0}
שני טורים בעמוד, כמו בספר. הטקסט ממלא את הטור הימני, ועובר לשמאלי.

{b align=center indent=0 keep}
מקור שני

{indent=0}
בסוף החלק שני הטורים מגיעים לאותו גובה.

[columns 1]
)TXT"},

    {"form", "he", "טופס למילוי במחשב", R"TXT(---
title: טופס
lang: he
page: A4
margins: 22 20 20 20
font: David
size: 12
justify: yes
frame: line
---
{align=center size=20 b}
שם הטופס

{align=center after=10}
נא למלא את כל השדות

{border=all line=#000000 thick=0.7 head-fill=#ebebeb head-color=#000000 zebra=no height=8mm gap=1.2}
| שם פרטי | שם משפחה | מספר זהות | טלפון |
|:-:|:-:|:-:|:-:|
| {cell name="שם פרטי"} | {cell name="שם משפחה"} | {:digits=9}{cell name="מספר זהות"} | {cell name="טלפון" ltr} |

כתובת {field name="רחוב ומספר"} עיר {field name="עיר" w=45mm}

{check name="מסכים לקבל הודעות"} אני מסכים לקבל הודעות בדואר אלקטרוני {field name="דואר אלקטרוני" ltr}

{border=all line=#000000 thick=0.7}
| {:height=40mm valign=top ruled=6}**הערות** {cell name="הערות" lines} |

[space 10mm]

{border=none}
| תאריך {field name="תאריך" center} | חתימה {line} |
)TXT"},

    {"worksheet", "he", "דף עבודה עם נוסחאות", R"TXT(---
title: דף עבודה
lang: he
page: A4
margins: 22 22 20 22
font: David
size: 13
footer-center: {page}
---
{border=none}
| שם {line} | כיתה {line w=30mm} | תאריך {line w=30mm} |

{align=center size=22 b color=#1f4e9e}
דף עבודה: חוק אוהם

1. נתון $V = 12 V$ ו-$R = 4 kΩ$. מה הזרם?

{height=24mm border=none}
| {:ruled=3} |

2. חשבו לפי הנוסחה:

$$ R_T = \frac{R_1 \cdot R_2}{R_1 + R_2} $$

{height=24mm border=none}
| {:ruled=3} |

3. סמנו את התשובה הנכונה:

{border=none size=13}
| {check name="א"} א. הזרם גדל | {check name="ב"} ב. הזרם קטן | {check name="ג"} ג. אין שינוי |

```draw {width=9cm alt="מעגל: סוללה ושני נגדים בטור"}
size 300 170
battery 40 40 90 V
line 40 40 40 20 180 20
resistor 180 20 65 name=R_1
resistor 180 85 65 name=R_2
line 180 150 40 150 40 130
```
)TXT"},

    {"blank", "en", "Empty document", R"TXT(---
lang: en
page: A4
margins: 25 22 25 22
font: Cambria
size: 11.5
justify: yes
footer-center: {page}
---
)TXT"},

    {"letter", "en", "Letter", R"TXT(---
title: Letter
lang: en
page: A4
margins: 25 25 25 25
font: Cambria
size: 12
---
{align=center size=20 b after=0}
Name of the office or the sender

{align=center size=10 color=#5b6875}
Street and number, city | Phone 000-0000000 | mail@example.com

---

{align=end}
%TODAY%

**Name of the addressee**\
Address

Dear Sir or Madam,

{b before=6}
Re: what the letter is about

Write the letter here. Click on any line of the page and put your own words in its place.

1. The first point.
2. The second point.

Yours faithfully,

[space 12mm]

Name
)TXT"},

    {"report", "en", "Report, with contents", R"TXT(---
title: Name of the report
author:
lang: en
page: A4
margins: 25 22 22 22
font: Cambria
size: 11.5
leading: 1.45
justify: yes
heading-rule: yes
accent: #1f4e9e
header-left: {title}
header-right: {chapter}
footer-center: {page}
---
[space 60mm]

{align=center size=34 b color=#1f4e9e}
Name of the report

{align=center size=16}
A second title

---page---

# Contents {quiet}

[toc]

---page---

# Introduction

Begin here. A **bold** word, an *italic* word, and a note at the foot of the page^[This is a footnote. Its number is set by itself.].

## A table

{caption="An example" widths="3 2 2" line=#000000 thick=0.5 zebra=no head-fill=#ececec head-color=#000000}
| Subject | Year | Amount |
|---|:-:|:-:|
| Income | 2026 | 1,200 |
| Expenses | 2026 | 950 |

## A graph

```draw {caption="An example" alt="A line that rises from left to right" width=11cm}
size 420 230
plot 50 20 330 160 0 12 0 100
axes Month | %
xticks 0 3 6 9 12
yticks 0 25 50 75 100
color blue
points 0,12 2,20 4,38 6,45 8,63 10,78 12,90
```

::: tip Good to know
A box like this one catches the eye.
:::

# Summary

End here.
)TXT"},

    {"form", "en", "Form to fill in on the computer", R"TXT(---
title: Form
lang: en
page: A4
margins: 22 20 20 20
font: Cambria
size: 11.5
frame: line
---
{align=center size=20 b}
Name of the form

{border=all line=#000000 thick=0.7 head-fill=#ebebeb head-color=#000000 zebra=no height=8mm gap=1.2}
| First name | Last name | ID number | Phone |
|:-:|:-:|:-:|:-:|
| {cell name="First name"} | {cell name="Last name"} | {:digits=9}{cell name="ID number"} | {cell name="Phone"} |

Address {field name="Address"} City {field name="City" w=45mm}

{check name="I agree"} I agree to receive messages at {field name="E-mail"}

{border=all line=#000000 thick=0.7}
| {:height=40mm valign=top ruled=6}**Remarks** {cell name="Remarks" lines} |

[space 10mm]

{border=none}
| Date {field name="Date" center} | Signature {line} |
)TXT"},
};

}  // namespace

QVector<Template> templates(const QString& language) {
    QVector<Template> out;
    const bool he = language == QLatin1String("he");
    const QString today = he ? QLocale(QLocale::Hebrew).toString(QDate::currentDate(), QStringLiteral("d 'ב'MMMM yyyy")) : QLocale(QLocale::English).toString(QDate::currentDate(), QStringLiteral("d MMMM yyyy"));
    const char* want = language == QLatin1String("he") ? "he" : "en";
    for (const Source& s : kTemplates)
        if (qstrcmp(s.language, want) == 0) out << Template{QLatin1String(s.id), QString::fromUtf8(s.name), QString::fromUtf8(s.text).replace(QLatin1String("%TODAY%"), today)};
    return out;
}

QString help() { return QString::fromUtf8(kHelp); }

}  // namespace yeria::compose
