# יריעה · Yeria

**עורך PDF חינמי בקוד פתוח לווינדוס — קל, מהיר, בעברית מלאה.**
*A free, open-source PDF editor for Windows — lightweight, fast, fully localized (Hebrew, English, Russian).*

![Yeria](docs/screenshots/hebrew-ui.png)

---

## עברית

יריעה היא תוכנה לצפייה, עריכה, חתימה והגנה על קובצי PDF, כתובה ב-C++ ‏(Qt 6 + PDFium + qpdf) כדי לרוץ היטב גם על מחשבים חלשים.

### יכולות
- **מסך פתיחה נוח**: אריחים גדולים לכל משימה (עריכת טקסט, מילוי וחתימה, המרה לוורד, הסרת סיסמה, הקטנת קובץ ועוד), וגודל תצוגה שאפשר להגדיל עד 250% לכל התוכנה: תפריטים, כפתורים וטקסט. כל המסך נגיש במקלדת ובקורא מסך.
- **קריאה נוחה**: תצוגת קריאה (טקסט גדול שמתאים את עצמו לחלון, בלי גלילה לצדדים), צבעי דף כהים או חמים, גלילה חלקה, ופס זום גדול בתחתית החלון.
- **צפייה**: גלילה רציפה, תצוגת ספר, התאמה לרוחב/לדף, תמונות ממוזערות, סימניות, חיפוש (כולל עברית), מצב כהה.
- **טפסים**: מילוי טפסים, יצירת טפסים חדשים (שדות טקסט, תיבות סימון, לחצני בחירה, רשימות נפתחות ותיבות רשימה) ושיטוח טפסים.
- **הערות**: הדגשה, קו תחתון, קו חוצה, פתקים, ציור חופשי, מלבנים, אליפסות, קווים וחצים, הוספת טקסט בכל שפה (כולל עברית מימין לשמאל), הוספת תמונות.
- **דפים**: סיבוב, מחיקה, הוספה (דף ריק / מקובץ / מתמונות), חילוץ, גרירה לשינוי סדר, פיצול, איחוד קבצים, חיתוך, כמה דפים לגיליון, היפוך סדר.
- **עריכת תוכן**: עריכה של טקסט קיים במסמך (גם בעברית: לוחצים על שורה ומקלידים), סימן מים, כותרות עליונות/תחתונות ומספרי עמודים, מספור בייטס, הזזה ומחיקה של אובייקטים בדף.
- **אבטחה**: הצפנת AES-256 עם הרשאות, הסרת אבטחה, **השחרה אמיתית** (מחיקת התוכן ולא רק כיסוי בשחור), חיפוש והשחרה, ניקוי מסמך (JavaScript, קבצים מוטמעים, נתונים מוסתרים). קוד JavaScript במסמכים לעולם אינו מופעל, וקישורים נפתחים רק באישור.
- **חתימה דיגיטלית**: חתימה גלויה או בלתי נראית בתקן PAdES, עם תעודות ממאגר ווינדוס (כולל כרטיס חכם וטוקן — ווינדוס מבקש את ה-PIN), קובצי PFX/P12 מוגני PIN, או מזהה דיגיטלי אישי שיריעה יוצרת ומצפינה ב-PIN שלכם. חתימה בכתב יד (ציור או תמונה), חותמת זמן מאושרת, אישור מסמך (DocMDP), ואימות חתימות מלא.
- **זיהוי טקסט (OCR)**: מנוע Tesseract מובנה עם עברית, אנגלית ורוסית (בלי הורדות נוספות), או מנוע ה-OCR של ווינדוס. הופך סריקות למסמכים שאפשר לחפש בהם ולהעתיק מהם.
- **הקטנת קבצים**: דחיסת תמונות ומבנה.
- **השוואת גרסאות**: שתי גרסאות של מסמך זו לצד זו, עם רשימת כל השינויים (נוסף בירוק, נמחק באדום, שונה בכתום), מעבר בין השינויים ב-F8, עותק של הגרסה החדשה שבו כל שינוי מסומן ומוסבר בהערה, ודוח שינויים. אפשר להשוות גם קובצי וורד.
- **חיפוש בתיקייה**: מציאת מילה בכל קובצי ה-PDF, וורד, אקסל ופאוורפוינט שבתיקייה (כולל תיקיות משנה) בלי לפתוח אותם, עם העמוד והמשפט של כל תוצאה. בחירה בתוצאה פותחת את הקובץ בעמוד הנכון.
- **המרה**: PDF לוורד (עם כותרות, רשימות, טבלאות ותמונות, ועברית מימין לשמאל), טבלאות מ-PDF לאקסל (מספרים נשארים מספרים, טבלה שנמשכת על כמה דפים נשארת בגיליון אחד), PDF ל-Markdown, יצירת PDF מקובצי וורד, אקסל ופאוורפוינט (דרך האופיס המותקן), והמרת קובצי וורד, אקסל ופאוורפוינט ל-Markdown בלי צורך באופיס.
- **תוסף לוורד**: מותקן מתוך יריעה (כלים > התקנת התוסף לוורד) בלי הרשאות מנהל, ומוסיף לוורד לשונית "יריעה" עם כפתורים גדולים: פתיחה כ-PDF ביריעה, חתימה כ-PDF ושמירה כ-Markdown.
- **ייצוא**: לתמונות, לטקסט, ל-HTML, חילוץ תמונות וקבצים מצורפים.
- **עוזר בינה מלאכותית מקומי** (Ollama): סיכום, הסבר ושאלות על המסמך — הכול על המחשב שלכם.
- **כתיבת מסמך** מהמילה הראשונה: כותבים בצד אחד ורואים את העמודים בצד השני. כותרות ותוכן עניינים, טבלאות, הערות שוליים, טורים כמו בספר, ניקוד, נוסחאות, מעגלים וגרפים, ושדות למילוי. את ה-PDF שנשמר אפשר לפתוח שוב ולהמשיך לכתוב.
- **חוזים**: סעיפים שממוספרים מאליהם, הפניות שמתעדכנות כשסעיף זז, ובדיקה שמוצאת מקומות שלא מולאו והגדרות שלא נעשה בהן שימוש. תיקונים שסומנו על ה-PDF נכנסים לטקסט בלחיצה.
- **בדיקה לפני שליחה**: מילים מתחת לריבוע שחור שעדיין אפשר להעתיק, הערות שנשכחו, שדות ריקים, שמות וקבצים בתוך ה-PDF.
- **מילוי הפרטים שלי**: שם, מספר זהות, כתובת וטלפון נכתבים פעם אחת ונכנסים לשדות הנכונים בכל טופס. הם נשמרים מוצפנים, רק במחשב שלכם.
- **שרת MCP**: עוזרי AI כמו Claude יכולים לעבוד עם קובצי PDF דרך יריעה, באופן מאובטח.

### התקנה ובנייה
ראו [docs/BUILDING.md](docs/BUILDING.md).

---

## English

Yeria is a PDF viewer/editor written in C++ (Qt 6, PDFium, qpdf), designed to run well on low-end PCs.

### Features
- **Start screen**: large task tiles (edit text, fill and sign, PDF to Word, remove a password, make smaller ...) and a display size for the whole application (menus, buttons, text) up to 250%. Fully usable with the keyboard and screen readers.
- **Comfortable reading**: reading view (large text that wraps to the window, no sideways scrolling), dark or warm page colours, smooth scrolling, and a large zoom bar.
- **View**: continuous scroll, book (two-page) view, fit width/page, thumbnails, bookmarks, fast search (RTL aware), dark mode.
- **Forms**: fill interactive forms, create new ones (text fields, check boxes, radio buttons, drop-down lists, list boxes), flatten.
- **Write a document** from its first word, on the page itself as in a word processor, in a tab beside the open files; the exact pages are one button away. Headings with a table of contents, lists, tables, footnotes, columns, pictures, formulas, circuits and logic gates, graphs, coloured boxes and form fields; vowel signs and Hebrew page numbers. The PDF is tagged for screen readers, carries its text inside, and can be opened and written on. AI programs can write documents this way too.
- **Contracts**: clauses that number themselves, mentions of clauses that follow them, and a second reading that finds places not filled in, defined words that are never used and clauses that are not there. Corrections marked on the PDF come back into the text with one click.
- **Check before sending**: words under a black box that can still be copied, forgotten comments, empty fields, names and files inside the PDF; each is shown on its page and mended with one click.
- **Fill in my details**: name, ID number, address and phone, written once (for several people, encrypted by Windows, on this computer only) and put into the right fields of every form, also one that was only printed.
- **Proof-reading**: replace, insert and delete text, comment on words, sticky notes, written the way Acrobat writes them so that typesetters see them there and the other way round; formatted comments, replies, a tick for what was done; a list sorted by place in the text, date, writer or kind.
- **Comment**: highlight, underline, strike-out, sticky notes, freehand ink, rectangles, ellipses, lines/arrows, add text in any language (proper Hebrew/Arabic shaping and bidi), add images.
- **Pages**: rotate, delete, insert (blank / from file / from images), extract, drag-and-drop reorder, split, combine, crop, N-up, reverse.
- **Content**: edit existing text in place (Hebrew and other right-to-left text included; keeps the document font when it has the letters), watermarks, headers/footers/page numbers, Bates numbering, move/delete page objects.
- **Security**: AES-256 encryption & permissions, remove security, **true redaction** (content is removed, not just covered), search & redact, sanitize (JavaScript, embedded files, hidden metadata). Document JavaScript is never executed; links open only after confirmation.
- **Digital signatures**: visible or invisible PAdES / PKCS#7 signatures using the Windows certificate store (smart cards and USB tokens — Windows asks for the PIN), PIN-protected PFX/P12 files, or a personal digital ID created by Yeria and encrypted with your PIN. Handwritten signature (draw or image), RFC 3161 trusted timestamps, certification (DocMDP), and full signature validation. Signing uses incremental updates, so existing signatures stay valid.
- **OCR** with the bundled Tesseract engine (Hebrew, English, Russian included; works offline) or the Windows OCR engine. It adds an invisible, searchable text layer.
- **Reduce file size**: image downsampling/recompression, object streams.
- **Compare versions**: two versions side by side with a list of every change (added in green, deleted in red, changed in orange), F8 to go from change to change, a copy of the newer version with every change marked and explained in a comment, and a report. Word files can be compared too.
- **Search in a folder**: find words in every PDF, Word, Excel and PowerPoint file of a folder (and its subfolders) without opening them, with the page and sentence of each match; choosing a result opens the file at that page.
- **Convert**: PDF to Word (headings, lists, tables, pictures, right-to-left text), PDF tables to Excel (numbers stay numbers; a table over several pages stays on one sheet), PDF to Markdown, PDF from Word/Excel/PowerPoint files (through the installed Microsoft Office or LibreOffice), and Word/Excel/PowerPoint to Markdown without Office.
- **Word add-in**: installed from Yeria (Tools > Install the Word add-in), per user, no administrator rights. Adds a "Yeria" ribbon tab with large buttons: open as PDF in Yeria, sign as PDF, save as Markdown. 64-bit and 32-bit Office.
- **Export**: images, text, HTML, extract images and attachments.
- **Local AI assistant** (Ollama): summarize, explain, ask about the document — stays on your PC.
- **MCP server** (`yeria-cli mcp`): lets AI agents such as Claude Desktop / Claude Code work with PDFs, confined to folders you allow, never modifying originals, and never signing in your name.

### Command line
```
yeria-cli list-tools
yeria-cli pdf_info --path C:\docs\form.pdf
yeria-cli pdf_merge --inputs "a.pdf;b.pdf" --output c.pdf
yeria-cli mcp --root C:\Users\me\Documents
```

### Building
See [docs/BUILDING.md](docs/BUILDING.md).

### License
Copyright (C) 2026 The Yeria authors. GNU GPL v3 or later ([LICENSE](LICENSE)), without any warranty.
Source code: https://github.com/Elazar613/Yeria

Yeria is built with Qt (LGPL-3.0), PDFium (BSD-3-Clause, Apache-2.0), qpdf (Apache-2.0), Tesseract and its language files (Apache-2.0), Leptonica (BSD-2-Clause), Tabler Icons (MIT) and others: [all of them, with their notices](licenses/THIRD-PARTY-NOTICES.txt). Most of the code was written with an AI assistant (Claude).

Privacy: Yeria collects nothing and sends your documents nowhere. Once a day it asks GitHub whether there is a new version (Preferences). The AI tools, the connection to AI programs and the trusted timestamp use other programs or the internet only when you turn them on.

Microsoft, Windows, Word, Excel and PowerPoint are trademarks of Microsoft; Adobe and Acrobat are trademarks of Adobe. They are named here only to say what Yeria works with. Yeria is not made, approved or sponsored by these companies.
