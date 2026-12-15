// Yeria - tool dialogs.
#pragma once

#include "core/QpdfTools.h"
#include "core/Tools.h"

#include <QDialog>
#include <QImage>
#include <QMap>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QRadioButton;
class QSpinBox;
class QFontComboBox;
class QToolButton;
class QLabel;
class QVBoxLayout;
class QFormLayout;

namespace yeria {
class PdfDocument;

// "All pages / current page / range" selector
class PageSelector : public QWidget {
    Q_OBJECT
public:
    PageSelector(int pageCount, int currentPage, QWidget* parent = nullptr, bool defaultAll = true);
    QList<int> pages(bool* ok = nullptr) const;  // 0-based
    void setRange(const QString& r);
private:
    int m_count, m_current;
    QRadioButton *m_all, *m_current_, *m_range;
    QLineEdit* m_edit;
};

class ColorButton : public QWidget {
    Q_OBJECT
public:
    explicit ColorButton(const QColor& c, QWidget* parent = nullptr);
    QColor color() const { return m_color; }
    void setColor(const QColor& c);
signals:
    void colorChanged(const QColor& c);
private:
    QColor m_color;
    QToolButton* m_btn;
};

QString askPassword(QWidget* parent, const QString& fileName, bool retry, bool* ok);

class EncryptDialog : public QDialog {
    Q_OBJECT
public:
    explicit EncryptDialog(QWidget* parent = nullptr);
    qpdftools::EncryptOptions options() const;
    void accept() override;
private:
    QLineEdit *m_user, *m_user2, *m_owner, *m_owner2;
    QCheckBox *m_requireOpen, *m_print, *m_highRes, *m_copy, *m_modify, *m_annotate, *m_forms, *m_assemble, *m_metadata;
};

class WatermarkDialog : public QDialog {
    Q_OBJECT
public:
    // `page`: a picture of the current page, for the preview
    WatermarkDialog(int pageCount, int current, QWidget* parent = nullptr, const QImage& page = QImage());
    tools::WatermarkOptions options() const;
    void remember() const;  // the choices are offered again next time
private:
    void updatePreview();
    QImage m_page;
    QLabel* m_preview = nullptr;
    QRadioButton *m_textMode, *m_imageMode;
    QLineEdit* m_text;
    QLineEdit* m_imagePath;
    QFontComboBox* m_font;
    ColorButton* m_color;
    QSpinBox *m_opacity, *m_angle, *m_size;
    QCheckBox* m_behind;
    PageSelector* m_pages;
};

class HeaderFooterDialog : public QDialog {
    Q_OBJECT
public:
    HeaderFooterDialog(int pageCount, int current, QWidget* parent = nullptr, bool batesMode = false);
    tools::HeaderFooterOptions options() const;
private:
    QLineEdit *m_hl, *m_hc, *m_hr, *m_fl, *m_fc, *m_fr, *m_batesPrefix;
    QFontComboBox* m_font;
    QDoubleSpinBox* m_size;
    ColorButton* m_color;
    QSpinBox *m_start, *m_margin, *m_digits;
    PageSelector* m_pages;
};

class PropertiesDialog : public QDialog {
    Q_OBJECT
public:
    explicit PropertiesDialog(PdfDocument* doc, QWidget* parent = nullptr);
    QMap<QString, QString> changedInfo() const;
    bool removeXmp() const;
private:
    QMap<QString, QLineEdit*> m_fields;
    QMap<QString, QString> m_original;
    QCheckBox* m_removeXmp;
};

class CompressDialog : public QDialog {
    Q_OBJECT
public:
    explicit CompressDialog(QWidget* parent = nullptr);
    bool compressImages() const;
    tools::CompressImagesOptions imageOptions() const;
    qpdftools::OptimizeOptions optimizeOptions() const;
private:
    QComboBox* m_preset;
    QCheckBox *m_images, *m_gray, *m_linearize, *m_objStreams;
    QSpinBox *m_dpi, *m_quality;
};

class ExportImagesDialog : public QDialog {
    Q_OBJECT
public:
    ExportImagesDialog(int pageCount, int current, QWidget* parent = nullptr);
    QString format() const;
    int dpi() const;
    int quality() const;
    QList<int> pages() const;
private:
    QComboBox* m_format;
    QSpinBox *m_dpi, *m_quality;
    PageSelector* m_pages;
};

class PageRangeDialog : public QDialog {
    Q_OBJECT
public:
    PageRangeDialog(const QString& title, const QString& text, int pageCount, int current, QWidget* parent = nullptr,
                    bool defaultAll = false);
    QList<int> pages() const;
    void addCheckBox(QCheckBox* box);
private:
    PageSelector* m_pages;
    QVBoxLayout* m_extra;
};

class TextBoxDialog : public QDialog {
    Q_OBJECT
public:
    explicit TextBoxDialog(QWidget* parent = nullptr);
    QString text() const;
    tools::TextStyle style() const;
    // editing a text box that is already on the page
    void setContent(const QString& text, const tools::TextStyle& style);
private:
    QPlainTextEdit* m_text;
    QFontComboBox* m_font;
    QDoubleSpinBox* m_size;
    ColorButton *m_color, *m_bg;
    QCheckBox *m_bold, *m_italic, *m_border, *m_fill;
    QComboBox* m_align;
};

class OcrDialog : public QDialog {
    Q_OBJECT
public:
    OcrDialog(int pageCount, int current, QWidget* parent = nullptr);
    QString language() const;
    QList<int> pages() const;
    int dpi() const;
private:
    QComboBox* m_lang;
    QSpinBox* m_dpi;
    PageSelector* m_pages;
};

class SanitizeDialog : public QDialog {
    Q_OBJECT
public:
    explicit SanitizeDialog(QWidget* parent = nullptr);
    qpdftools::SanitizeOptions options() const;
private:
    QCheckBox *m_js, *m_files, *m_meta, *m_links, *m_comments;
};

class SplitDialog : public QDialog {
    Q_OBJECT
public:
    SplitDialog(int pageCount, bool hasBookmarks, QWidget* parent = nullptr);
    int mode() const;  // 0 = every N, 1 = ranges, 2 = bookmarks, 3 = size
    int every() const;
    qint64 maxBytes() const;
    QList<QList<int>> ranges(int pageCount, bool* ok) const;
private:
    QRadioButton *m_every, *m_ranges, *m_bookmarks, *m_size;
    QSpinBox* m_n;
    QDoubleSpinBox* m_mb;
    QLineEdit* m_rangeEdit;
};

class MergeDialog : public QDialog {
    Q_OBJECT
public:
    explicit MergeDialog(const QStringList& initial, QWidget* parent = nullptr);
    QStringList files() const;
private:
    void addFiles();
    QListWidget* m_list;
};

class NUpDialog : public QDialog {
    Q_OBJECT
public:
    explicit NUpDialog(QWidget* parent = nullptr);
    int cols() const;
    int rows() const;
    QSizeF sheet() const;
private:
    QComboBox *m_layout, *m_size;
};

class InsertBlankDialog : public QDialog {
    Q_OBJECT
public:
    InsertBlankDialog(QSizeF current, QWidget* parent = nullptr);
    QSizeF pageSize() const;
    int count() const;
private:
    QComboBox* m_size;
    QSpinBox* m_count;
    QSizeF m_current;
};

// Properties of a new form field (type, name, options ...)
class FieldDialog : public QDialog {
    Q_OBJECT
public:
    FieldDialog(qpdftools::FieldKind kind, const QStringList& existingNames, QWidget* parent = nullptr);
    qpdftools::FieldSpec spec() const;  // without page / rect
    void accept() override;
private:
    void updateRows();
    QString suggestName() const;
    QStringList m_existing, m_radioGroups;
    QFormLayout* m_form;
    QComboBox *m_kind, *m_align;
    QLineEdit *m_name, *m_tooltip, *m_value, *m_export;
    QPlainTextEdit* m_options;
    QCheckBox *m_checked, *m_multiline, *m_editable, *m_required, *m_readOnly;
    QSpinBox *m_maxLen, *m_fontSize;
    bool m_nameEdited = false;
};

QSizeF paperSize(const QString& id);  // "A4", "A3", "A5", "Letter", "Legal"

void showAbout(QWidget* parent);

}  // namespace yeria
