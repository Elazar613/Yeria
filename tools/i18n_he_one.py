"""Hebrew for a count of one, where it differs from the plural ("קובץ אחד", not "1 קבצים").

fill_ts.py puts these in the first plural form of the Hebrew translation (Qt uses it for n == 1);
the plural form comes from i18n_he.py.
"""
HE_ONE = {
    "%n change(s): ": "שינוי אחד: ",
    "%n item(s) to check by eye.": "דבר אחד לבדוק בעין.",
    "%n problem(s) found": "נמצאה בעיה אחת",
    "%n passed": "אחד תקין",
    "%n to check by eye": "אחד לבדוק בעין",
    "%n file(s) to work on": "קובץ אחד לעבודה",
    "%n not suitable for this action": "אחד לא מתאים לפעולה הזו",
    "%n file(s) done.": "קובץ אחד הושלם.",
    "%n file(s) could not be done:": "קובץ אחד לא הושלם:",
    "%n change(s)": "שינוי אחד",
    "%n change(s) marked. Saved to:\n%1": "סומן שינוי אחד. נשמר ב:\n%1",
    "Delete %n page(s)?": "למחוק דף אחד?",
    "%n area(s) marked for redaction. Applying removes the content permanently.":
        "אזור אחד סומן להשחרה. ההחלה מוחקת את התוכן לצמיתות.",
    "%n image(s) exported": "תמונה אחת יוצאה",
    "%n image(s) saved.": "תמונה אחת נשמרה.",
    "%n file(s) created in:\n%1": "נוצר קובץ אחד בתיקייה:\n%1",
    "Size: %1 → %2 (%3% smaller).\n%n image(s) recompressed.\nSave the document to keep the result.":
        "גודל: %1 ← %2 (קטן ב-%3%).\nתמונה אחת נדחסה מחדש.\nשמרו את המסמך כדי לשמור על התוצאה.",
    "%n word(s) recognized": "זוהתה מילה אחת",
    "%n item(s) removed. Save the document to keep the result.": "הוסר פריט אחד. שמרו את המסמך כדי לשמור על התוצאה.",
    "%n occurrence(s) marked. Review them and click \"Apply redactions\".":
        "סומן מופע אחד. בדקו אותו ולחצו על \"החלת השחרות\".",
    "%n page(s) are bigger than the size asked for even alone, so their files are bigger too. "
    "\"Make the file smaller\" (Tools) can shrink the pictures in them.":
        "עמוד אחד גדול מהגודל שביקשתם גם לבדו, ולכן הקובץ שלו גדול יותר. \"הקטנת הקובץ\" (בכלים) יכולה להקטין את התמונות בו.",
    "%n field(s) were added. Click a field to type in it, and press Tab to go to the next one.":
        "נוסף שדה אחד. לוחצים עליו כדי להקליד בו.",
    "%1 (%n match(es))": "%1 (תוצאה אחת)",
    "%n file(s) searched": "נבדק קובץ אחד",
    "found in %n file(s)": "נמצא בקובץ אחד",
    "%n match(es)": "תוצאה אחת",
    "%n file(s) could not be read (protected with a password or damaged)": "קובץ אחד לא נקרא (מוגן בסיסמה או פגום)",
    "%n page(s) scanned; the text was recognized": "נסרק עמוד אחד; הטקסט זוהה",
    "%n page(s) scanned": "נסרק עמוד אחד",
    "Delete \"%1\" and the %n bookmark(s) under it?": "למחוק את \"%1\" ואת הסימנייה שתחתיה?",
    "Yeria closed unexpectedly while %n document(s) had changes that were not saved.":
        "יריעה נסגרה באופן לא צפוי, ובמסמך היו שינויים שלא נשמרו.",
    "%n signature(s); %1 valid and trusted.": "חתימה אחת; %1 תקפות ומהימנות.",
    "Not needed for %n page(s).": "לא נדרש במסמך של עמוד אחד.",
    "%n link(s) without a description.": "קישור אחד בלי תיאור.",
    "%n field(s) without a description: a screen reader says only \"edit box\".": "שדה אחד בלי תיאור: קורא המסך אומר רק \"תיבת עריכה\".",
    "%n picture(s) without a description of what they show.": "תמונה אחת בלי תיאור של מה שהיא מראה.",
    "%n table(s) without header cells.": "טבלה אחת בלי תאי כותרת.",
    "%n heading(s).": "כותרת אחת.",
    "%n list(s).": "רשימה אחת.",
    "%n font(s) are not embedded.": "גופן אחד אינו מוטמע.",
    "%n comment(s) have no appearance.": "להערה אחת אין מראה.",
    "Found %n time(s).": "נמצא פעם אחת.",
    "Replaced %n time(s)": "הוחלף פעם אחת",
    "on %n page(s). Ctrl+Z undoes all of it.": "בעמוד אחד. Ctrl+Z מבטל הכול.",
    "A booklet of %n page(s), to print on both sides of A4 sheets and fold in the middle.":
        "חוברת של עמוד אחד, להדפסה דו-צדדית על דף A4 ולקיפול באמצע.",
    "%n page(s)": "עמוד אחד",
    "%n word(s)": "מילה אחת",
    "%n thing(s) to look at:": "דבר אחד לראות:",
    "%n correction(s) came with the PDF:": "תיקון אחד הגיע עם ה-PDF:",
    "%n correction(s) were carried out. Ctrl+Z takes them back one by one.": "תיקון אחד בוצע. Ctrl+Z מחזיר אותו.",
    "%n thing(s) must be looked at before sending": "דבר אחד שחייבים לבדוק לפני השליחה",
    "%n thing(s) worth knowing before sending": "דבר אחד שכדאי לדעת לפני השליחה",
    "%n field(s) will be filled in: %1": "שדה אחד יתמלא: %1",
    "%n field(s) were filled in. Look them over; Ctrl+Z takes them back.": "שדה אחד מולא. Ctrl+Z מבטל.",
}
