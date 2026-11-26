// Graceful shutdown for automated checks. The throw-away test project is first saved into %TEMP%
// so it has no unsaved changes: quitting (or closing) a modified project pops "save changes?",
// and answering that prompt makes AE raise "internal verification failure {no current context}".
(function () {
    app.beginSuppressDialogs();
    try {
        if (app.project && app.project.numItems > 0) {
            app.project.save(new File(Folder.temp.fsName + "/DragSpeed_autotest.aep"));
        }
    } catch (e) {}
    app.endSuppressDialogs(false);
    app.quit();
})();
