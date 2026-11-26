(function () {
    app.beginSuppressDialogs();
    // Never close the current project: closing it (even with DO_NOT_SAVE_CHANGES) pops
    // "save changes?", and answering that prompt makes AE raise "{no current context}".
    // The test comp is simply created inside whatever project is open.
    if (!app.project) app.newProject();
    var videoFile = new File("D:/AI_Project/DragSpeed/Video/Ceshi.mp4");
    var footageItem = app.project.importFile(new ImportOptions(videoFile));
    var comp = app.project.items.addComp(
        "Ceshi_DragSpeed",
        footageItem.width,
        footageItem.height,
        footageItem.pixelAspect,
        footageItem.duration,
        footageItem.frameRate > 1 ? footageItem.frameRate : 30.0
    );
    var layer = comp.layers.add(footageItem);
    layer.selected = true;
    comp.openInViewer();
    comp.time = 2.0;
    app.endSuppressDialogs(false);
    var flag = new File("D:/AI_Project/DragSpeed/build/ae_ready.flag");
    flag.open("w");
    flag.writeln("READY");
    flag.close();
})();
