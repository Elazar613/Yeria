// Yeria - main window.
#pragma once

#include "ui/PdfView.h"

#include <QHash>
#include <QMainWindow>
#include <QPointer>

class QAction;
class QActionGroup;
class QComboBox;
class QLabel;
class QMenu;
class QSpinBox;
class QTabWidget;
class QToolButton;
class QSlider;
class QListWidget;

namespace yeria {

class DocumentTab;
class Updater;
class WriterWindow;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    MainWindow();
    void openFiles(const QStringList& files);
    DocumentTab* currentTab() const;
    // shows a document that was brought back after a crash (see Recovery)
    void addRecoveredTab(DocumentTab* tab) { addTab(tab); }

protected:
    void closeEvent(QCloseEvent* e) override;
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dropEvent(QDropEvent* e) override;
    void changeEvent(QEvent* e) override;

private slots:
    void openDialog();
    // conversion
    void convertPdfToWord();
    void convertPdfToExcel();
    void compareDocuments();
    void searchInFolder();
    void openSearchResult(const QString& path, int page, const QString& query);
    void convertPdfToMarkdown();
    void createPdfFromOffice();
    void convertFilesToMarkdown();
    void toggleWordAddin();
    void offerWordAddin();
    void checkForUpdates();
    void editShortcuts();
    void importFromAddin(const QString& spec);
    void newBlank();
    void writeNew();
    void continueWriting();
    void createFromImages();
    void scanToPdf();
    void createFromClipboard();
    void combineFiles();
    void batchFiles();
    void translateDocument();
    void askToBeDefault();
    bool closeTab(int index);
    void onTabChanged();
    void updateActions();
    void updateRecentMenu();
    void preferences();
    void mcpSetup();
    void setUiScale(int percent);

private:
    void createActions();
    void createMenus();
    void createToolBar();
    void createWelcome();
    void refreshAddWordButton();
    void refreshUpdateButton();
    void runOnPdf(const QString& title, const std::function<void(DocumentTab*)>& fn);
    void addTab(DocumentTab* tab);
    void openData(const QByteArray& data, const QString& title);
    void addWriter(WriterWindow* w);
    QAction* act(const QString& icon, const QString& text, const QKeySequence& key = {}, const QString& tip = {});
    QAction* toolAction(PdfView::Tool t, const QString& icon, const QString& text, const QKeySequence& key = {});
    template <typename F>
    void onTab(QAction* a, F&& fn);

    QTabWidget* m_tabs;
    QWidget* m_welcome;  // the first tab, always: the way back to everything that can be done
    QAction* m_closeAct = nullptr;
    WriterWindow* currentWriter() const;
    void keepHomeFirst();
    class HomePage* m_home = nullptr;
    QPointer<class FolderSearchDialog> m_folderSearch;
    QToolBar* m_mainToolbar = nullptr;
    QToolBar* m_proofBar = nullptr;
    QAction* m_proofAct = nullptr;
    void setProofing(bool on);
    QMenu* m_scaleMenu = nullptr;
    QMenu* m_recentMenu = nullptr;
    QLabel *m_pageLabel, *m_zoomLabel;
    QSpinBox* m_pageSpin;
    QLabel* m_pageCountLabel;
    QComboBox* m_zoomCombo;
    QToolButton* m_colorBtn;
    QActionGroup* m_toolGroup;
    QHash<int, QAction*> m_toolActions;
    QList<QAction*> m_docActions;  // enabled only with a document

    QAction *m_undo, *m_redo, *m_save, *m_sidebar, *m_facing, *m_continuous, *m_bookRtl, *m_bookLtr, *m_cover;
    QAction* m_reading = nullptr;
    QSlider* m_zoomSlider = nullptr;
    QToolButton *m_zoomOutBtn = nullptr, *m_zoomInBtn = nullptr;
    QAction* m_mySignatureAct = nullptr;
    QAction* m_stampAct = nullptr;
    QAction* m_readAloud = nullptr;
    QAction *m_addWordAct = nullptr, *m_updateAct = nullptr;
    Updater* m_updater = nullptr;
};

}  // namespace yeria
