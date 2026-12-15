import QtQuick
import QtQuick.Controls

Item {
    id: page
    property int pageIndex: 0
    property real displayScale: 1
    property int renderWidth: 0

    width: Math.max(1, Math.round(backend.pageWidth(pageIndex) * displayScale))
    height: Math.max(1, Math.round(backend.pageHeight(pageIndex) * displayScale))

    function updateRenderWidth() {
        renderWidth = Math.ceil(width * Screen.devicePixelRatio / 64) * 64
    }

    onWidthChanged: renderTimer.restart()
    Component.onCompleted: {
        updateRenderWidth()
        refreshMarkups()
        refreshTextBoxes()
    }
    Timer { id: renderTimer; interval: 120; onTriggered: page.updateRenderWidth() }

    Rectangle {
        anchors.fill: parent
        anchors.margins: -2
        color: "#60000000"
        radius: 2
    }
    Rectangle { anchors.fill: parent; color: "white" }

    Image {
        id: shown
        anchors.fill: parent
        cache: true
        smooth: true
    }

    Image {
        id: loader
        visible: false
        asynchronous: true
        cache: true
        source: page.renderWidth > 0
            ? "image://pages/" + backend.generation + "/" + page.pageIndex + "/" + page.renderWidth
            : ""
        onStatusChanged: if (status === Image.Ready) shown.source = source
    }

    Connections {
        target: backend
        function onDocumentChanged() {
            shown.source = ""
            markupsDirty = true
            refreshMarkups()
            refreshTextBoxes()
            clearSelection()
        }
        function onMarkupRevisionChanged() { markupsDirty = true }
    }

    // The overlay redraws from the backend list when a markup is added or a
    // new document opens; revision-gated so the list is fetched once per change.
    property bool markupsDirty: true
    property var pageMarkups: []

    function refreshMarkups() {
        pageMarkups = backend.markupRevision >= 0
            ? backend.markupsForPage(page.pageIndex)
            : []
        markupsDirty = false
    }

    onMarkupsDirtyChanged: refreshMarkups()
    onPageIndexChanged: {
        markupsDirty = true
        refreshMarkups()
        refreshTextBoxes()
        clearSelection()
    }

    // --- Text selection ---------------------------------------------------
    // Selection is rect-based like PDF.js: the drag selects whole text runs,
    // drawn as one overlay rect per text box it covers, in normalized page
    // coordinates that the backend turns into markup quads.
    property var textBoxes: []
    property var selectionRects: []   // normalized, what addMarkup/copy receive
    property bool selecting: false
    property point dragStart
    property point dragEnd
    readonly property bool hasSelection: selectionRects.length > 0

    function refreshTextBoxes() {
        textBoxes = backend.hasDocument ? backend.textBoxesForPage(page.pageIndex) : []
    }

    function updateSelection() {
        const x1 = Math.min(dragStart.x, dragEnd.x) / width
        const y1 = Math.min(dragStart.y, dragEnd.y) / height
        const x2 = Math.max(dragStart.x, dragEnd.x) / width
        const y2 = Math.max(dragStart.y, dragEnd.y) / height
        const rects = []
        for (const box of textBoxes) {
            const left = Math.max(box.x, x1)
            const top = Math.max(box.y, y1)
            const right = Math.min(box.x + box.width, x2)
            const bottom = Math.min(box.y + box.height, y2)
            if (right > left && bottom > top)
                rects.push(Qt.rect(left, top, right - left, bottom - top))
        }
        selectionRects = rects
    }

    function copySelection() {
        if (hasSelection)
            backend.copyText(backend.textInRects(page.pageIndex, selectionRects))
        clearSelection()
    }

    function markupSelection(kind) {
        if (!hasSelection)
            return
        const color = kind === "highlight" ? theme.yellow : theme.accent
        backend.addMarkup(page.pageIndex, selectionRects, kind, color)
        clearSelection()
    }

    function clearSelection() {
        selecting = false
        selectionRects = []
        markupPopup.visible = false
    }

    Repeater {
        // Markup annotations already in the file, plus ones added this session.
        model: page.pageMarkups
        delegate: Repeater {
            id: markup
            required property var modelData
            readonly property string kind: modelData.kind
            readonly property color markupColor: modelData.color
            model: modelData.quads
            delegate: Item {
                id: quad
                required property var modelData
                x: modelData.x * page.width
                y: modelData.y * page.height
                width: Math.max(1, modelData.width * page.width)
                height: Math.max(1, modelData.height * page.height)

                Rectangle {
                    visible: markup.kind === "highlight"
                    anchors.fill: parent
                    color: markup.markupColor
                    opacity: 0.35
                }
                Rectangle {
                    visible: markup.kind === "underline" || markup.kind === "squiggly"
                    anchors.bottom: parent.bottom
                    width: parent.width
                    height: Math.max(1, page.height * 0.004)
                    color: markup.markupColor
                }
                Rectangle {
                    visible: markup.kind === "strikeout"
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width
                    height: Math.max(1, page.height * 0.004)
                    color: markup.markupColor
                }
            }
        }
    }

    // Selection overlays live between the rendered page and the form fields,
    // so form widgets stay clickable while the page text selects.
    Repeater {
        model: page.selectionRects
        delegate: Rectangle {
            required property var modelData
            x: modelData.x * page.width
            y: modelData.y * page.height
            width: Math.max(1, modelData.width * page.width)
            height: Math.max(1, modelData.height * page.height)
            color: theme.accent
            opacity: 0.35
        }
    }

    MouseArea {
        id: selectArea
        anchors.fill: parent
        enabled: backend.hasDocument
        cursorShape: Qt.IBeamCursor
        onPressed: (mouse) => {
            page.selecting = true
            page.dragStart = Qt.point(mouse.x, mouse.y)
            page.dragEnd = page.dragStart
            page.selectionRects = []
            markupPopup.visible = false
        }
        onPositionChanged: (mouse) => {
            if (page.selecting) {
                page.dragEnd = Qt.point(mouse.x, mouse.y)
                page.updateSelection()
            }
        }
        onReleased: (mouse) => {
            page.selecting = false
            page.updateSelection()
            if (page.hasSelection)
                page.showMarkupPopup(mouse.x, mouse.y)
        }
    }

    function showMarkupPopup(x, y) {
        markupPopup.visible = true
        markupPopup.x = Math.max(4, Math.min(x - markupPopup.width / 2, width - markupPopup.width - 4))
        markupPopup.y = Math.max(4, Math.min(y + 12, height - markupPopup.height - 4))
    }

    Rectangle {
        id: markupPopup
        visible: false
        width: popupRow.implicitWidth + 12
        height: popupRow.implicitHeight + 8
        color: theme.lighterBackground
        border.color: theme.foreground
        border.width: 1
        opacity: 0.97

        Row {
            id: popupRow
            anchors.centerIn: parent
            spacing: 2
            Button {
                text: qsTr("Copy")
                flat: true
                onClicked: page.copySelection()
            }
            Button {
                text: qsTr("Highlight")
                flat: true
                onClicked: page.markupSelection("highlight")
            }
            Button {
                text: qsTr("Underline")
                flat: true
                onClicked: page.markupSelection("underline")
            }
        }
    }

    Repeater {
        model: {
            return backend.generation >= 0 ? backend.formFieldsForPage(page.pageIndex) : [];
        }
        delegate: Item {
            id: fieldRoot
            required property var modelData
            x: modelData.x * page.width
            y: (1 - modelData.y - modelData.height) * page.height
            width: Math.max(1, modelData.width * page.width)
            height: Math.max(1, modelData.height * page.height)
            property var liveValue: {
                return backend.formsRevision >= 0 ? backend.formFieldValue(modelData.id) : undefined;
            }

            TextField {
                anchors.fill: parent
                visible: fieldRoot.modelData.type === "text"
                text: fieldRoot.modelData.value
                readOnly: fieldRoot.modelData.readOnly
                font.pixelSize: Math.max(8, Math.min(16, height * 0.62))
                leftPadding: 2
                rightPadding: 2
                topPadding: 0
                bottomPadding: 0
                selectByMouse: true
                background: Rectangle {
                    color: "white"
                    border.color: parent.activeFocus ? "#d8a900" : "#66888888"
                    border.width: 1
                }
                onEditingFinished: backend.setFormText(fieldRoot.modelData.id, text)
            }

            ComboBox {
                anchors.fill: parent
                visible: fieldRoot.modelData.type === "choice"
                model: fieldRoot.modelData.choices
                editable: Boolean(fieldRoot.modelData.editable)
                currentIndex: editable ? -1 : Number(fieldRoot.liveValue)
                editText: editable ? String(fieldRoot.liveValue) : ""
                enabled: !fieldRoot.modelData.readOnly
                font.pixelSize: Math.max(8, Math.min(14, height * 0.6))
                onActivated: backend.setFormChoice(fieldRoot.modelData.id, index)
                onAccepted: backend.setFormChoiceText(fieldRoot.modelData.id, editText)
            }

            CheckBox {
                anchors.centerIn: parent
                width: Math.min(parent.width, parent.height)
                height: width
                visible: fieldRoot.modelData.type === "button"
                checked: Boolean(fieldRoot.liveValue)
                enabled: !fieldRoot.modelData.readOnly
                onClicked: backend.setFormButton(fieldRoot.modelData.id, checked)
            }

            RadioButton {
                anchors.centerIn: parent
                width: Math.min(parent.width, parent.height)
                height: width
                visible: fieldRoot.modelData.type === "radio"
                checked: Boolean(fieldRoot.liveValue)
                enabled: !fieldRoot.modelData.readOnly
                onClicked: backend.setFormButton(fieldRoot.modelData.id, true)
            }

            Button {
                anchors.fill: parent
                visible: fieldRoot.modelData.type === "push"
                text: fieldRoot.modelData.caption
                enabled: false
                font.pixelSize: Math.max(8, Math.min(14, height * 0.6))
            }

            Rectangle {
                anchors.fill: parent
                visible: fieldRoot.modelData.type === "signature"
                color: "#10d8a900"
                border.color: "#66d8a900"
                border.width: 1
            }
        }
    }
}
