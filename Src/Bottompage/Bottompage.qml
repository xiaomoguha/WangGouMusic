import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Window 2.15
import Qt5Compat.GraphicalEffects
import "../BasicConfig"
import "../ToolWindow"

Rectangle {
    id: controlBar
    color: AppTheme.bgBottomBarInner

    // 播放列表弹窗的队列镜像同步：加载更多时增量 append，保留滚动位置（不弹回/不闪）
    function makeQueueItem(s) {
        return {
            "title": s.title,
            "singername": s.singername,
            "duration": s.duration,
            "songhash": s.songhash
        }
    }
    function syncQueueModel() {
        if (!playlistmanager) {
            queueModel.clear()
            return
        }
        var q = playlistmanager.type === 1 ? playlistmanager.togetherplaylist : playlistmanager.playlist
        var qCount = q.count   // SongListModel::count()，替代原 QVariantList.length
        // 前缀一致（末尾追加）-> 只 append 差量，保留 contentY；否则整体重建
        var prefixOk = queueModel.count > 0 && qCount >= queueModel.count
        if (prefixOk) {
            for (var i = 0; i < queueModel.count; i++) {
                if (queueModel.get(i).songhash !== q.get(i).songhash) {
                    prefixOk = false
                    break
                }
            }
        }
        if (prefixOk) {
            for (var j = queueModel.count; j < qCount; j++) queueModel.append(makeQueueItem(q.get(j)))
        } else {
            queueModel.clear()
            for (var k = 0; k < qCount; k++) queueModel.append(makeQueueItem(q.get(k)))
        }
    }

    // 整窗统一渐变：本面板切片（面板根色在 main.qml 改为透明时生效）。
    PanelBackdrop {
        baseColor: AppTheme.bgBottomBar
        panelTopY: BasicConfig.windowHeight - controlBar.height
    }

    // 顶部渐变分隔线
    Rectangle {
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: 1
        gradient: Gradient {
            orientation: Gradient.Horizontal
            GradientStop {
                position: 0.0
                color: "transparent"
            }
            GradientStop {
                position: 0.3
                color: AppTheme.accentDim
            }
            GradientStop {
                position: 0.5
                color: AppTheme.accentGlow
            }
            GradientStop {
                position: 0.7
                color: AppTheme.accentDim
            }
            GradientStop {
                position: 1.0
                color: "transparent"
            }
        }
    }

    // 拿不到播放地址时提示（共享号被踢 / 网络异常）——Popup 挂在窗口 Overlay 层，
    // 不会被主内容区盖住；显示在底栏上方，3 秒自动关闭
    Popup {
        id: urlErrorToast
        x: (parent.width - width) / 2
        y: -height - 10
        width: Math.max(260, Math.min(440, urlErrorText.implicitWidth + 48))
        height: 38
        modal: false
        dim: false
        closePolicy: Popup.NoAutoClose
        padding: 0

        background: Rectangle {
            radius: 10
            color: AppTheme.bgOverlay
            border.color: AppTheme.errorColor
            border.width: 1
        }
        contentItem: Text {
            id: urlErrorText
            leftPadding: 20
            rightPadding: 20
            text: "获取播放地址失败"
            color: AppTheme.errorColor
            font.pixelSize: AppTheme.fontSizeBody
            font.weight: Font.DemiBold
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }

        Timer { id: urlErrorTimer; interval: 3000; onTriggered: urlErrorToast.close() }
        function show(msg) {
            if (msg) urlErrorText.text = msg
            urlErrorTimer.restart()
            open()
        }
        Connections {
            target: playlistmanager
            function onSongUrlFailed(reason) { urlErrorToast.show(reason) }
            function onClimaxPreviewFailed(reason) { urlErrorToast.show(reason) }
        }
    }

    // 主内容区域 - 横向布局
    Row {
        anchors.fill: parent
        anchors.leftMargin: 20
        anchors.rightMargin: 4
        spacing: 4

        // ========== 左侧：歌曲信息 ==========
        Row {
            id: leftSection
            width: albumCoverContainer.width + spacing + songInfoColumn.width
            height: parent.height
            spacing: 12

            // 专辑封面（圆角正方形）
            Rectangle {
                id: albumCoverContainer
                width: 65
                height: 65
                radius: 14
                anchors.verticalCenter: parent.verticalCenter
                clip: true
                // hover 轻微放大，作为"鼠标已放上"的反馈（点击进播放详情页）
                scale: coverHover.hovered ? 1.06 : 1.0
                Behavior on scale { NumberAnimation { duration: AppTheme.animFast; easing.type: Easing.OutCubic } }
                HoverHandler {
                    id: coverHover
                    cursorShape: Qt.PointingHandCursor
                }

                Image {
                    id: albumCover
                    anchors.fill: parent
                    source: playlistmanager ? (playlistmanager.union_cover === "" ? "qrc:/image/touxi.jpg" : playlistmanager.union_cover) : "qrc:/image/touxi.jpg"
                    fillMode: Image.PreserveAspectCrop
                    asynchronous: true
                    cache: true
                    mipmap: true
                    sourceSize.width: 130
                    sourceSize.height: 130
                    // Rectangle.clip 不裁圆角，圆角正方形需 OpacityMask。
                    layer.enabled: true
                    layer.effect: OpacityMask {
                        maskSource: Rectangle {
                            width: 65
                            height: 65
                            radius: 14
                        }
                    }

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.lyricsOpened = !root.lyricsOpened
                    }
                }

                // 遮罩：只在播放中显示（播放指示器）
                Rectangle {
                    anchors.fill: parent
                    radius: 14
                    color: "#40000000"
                    visible: albumCoverContainer.isCoverPlaying

                    NowPlayingIndicator {
                        anchors.centerIn: parent
                        // 只在最小化/隐藏窗口时停，失焦但仍可见时继续动（0.8.0 行为）
                        visible: albumCoverContainer.isCoverPlaying && root.appActive
                        active: root.appActive
                        playing: playlistmanager ? !playlistmanager.isPaused : true
                    }
                }
                // 封面在播 = 有歌且未暂停
                readonly property bool isCoverPlaying: playlistmanager && playlistmanager.currentSonghash !== "" && !playlistmanager.isPaused
            }

            // 歌曲名称和歌手
            Column {
                id: songInfoColumn
                anchors.verticalCenter: parent.verticalCenter
                spacing: 2
                // 宽度贴合实际文字（短歌名不留空，让歌词紧跟歌名尾端）；长名上限 80 省略号
                width: Math.min(Math.max(songNameText.implicitWidth, singerNameText.implicitWidth), 80)

                // 歌名（超出列宽时连续向左滚动，穿墙式无缝循环）
                Item {
                    id: songNameClip
                    width: parent.width
                    height: songNameText.implicitHeight
                    clip: true
                    property real unitWidth: songNameText.implicitWidth + 28
                    property bool overflow: songNameText.implicitWidth > width
                    // hover：微微放大 + 主题色，提示"可点搜索"；缩放挂在 clip 容器上
                    // （整块带裁剪结果一起放大，不会把文字边缘裁掉）
                    readonly property bool hovered: songNameHover.hovered
                    scale: hovered ? 1.05 : 1.0
                    transformOrigin: Item.Left
                    Behavior on scale { NumberAnimation { duration: AppTheme.animFast; easing.type: Easing.OutCubic } }
                    HoverHandler {
                        id: songNameHover
                        cursorShape: Qt.PointingHandCursor
                    }
                    TapHandler {
                        onTapped: {
                            var kw = playlistmanager ? playlistmanager.currentTitle : ""
                            if (kw !== "")
                                BasicConfig.requestSearch(kw)
                        }
                    }
                    Row {
                        id: songNameRow
                        spacing: 28
                        Text {
                            id: songNameText
                            text: playlistmanager ? (playlistmanager.currentTitle === "" ? "默认歌曲" : playlistmanager.currentTitle) : "........"
                            font.family: AppTheme.fontFamily
                            font.pixelSize: AppTheme.fontSizeBodyLg
                            font.bold: true
                            color: songNameClip.hovered ? AppTheme.accent : AppTheme.textSongTitle
                            Behavior on color { ColorAnimation { duration: AppTheme.animFast } }
                        }
                        Text {
                            text: songNameText.text
                            font.family: AppTheme.fontFamily
                            font.pixelSize: AppTheme.fontSizeBodyLg
                            font.bold: true
                            color: songNameClip.hovered ? AppTheme.accent : AppTheme.textSongTitle
                            visible: songNameClip.overflow
                        }
                        // 33ms Timer 步进滚动（~30fps）：NumberAnimation 按 60Hz 驱动，
                        // 会把整窗钉在 60fps 重绘；线性滚动 30fps 视觉无差
                        Timer {
                            id: songNameScroll
                            interval: 50
                            repeat: true
                            // 窗口最小化/隐藏时停止（appActive 见 main.qml），否则渲染循环不得休眠
                            running: songNameClip.overflow && root.appActive
                            onRunningChanged: if (running) songNameRow.x = 0
                            onTriggered: {
                                var dur = Math.max(3000, songNameClip.unitWidth * 40)
                                songNameRow.x -= songNameClip.unitWidth * interval / dur
                                if (songNameRow.x <= -songNameClip.unitWidth)
                                    songNameRow.x += songNameClip.unitWidth
                            }
                        }
                        // overflow 关闭（短文字）时把 x 归零，避免停在负值导致左边字被裁
                        Connections {
                            target: songNameClip
                            function onOverflowChanged() {
                                if (!songNameClip.overflow) songNameRow.x = 0
                            }
                        }
                    }
                }

                // 歌手名（超出列宽时连续向左滚动）
                Item {
                    id: singerNameClip
                    width: parent.width
                    height: singerNameText.implicitHeight
                    clip: true
                    property real unitWidth: singerNameText.implicitWidth + 28
                    property bool overflow: singerNameText.implicitWidth > width
                    // hover：微微放大 + 主题色（同歌名），点击按歌手名搜索
                    readonly property bool hovered: singerNameHover.hovered
                    scale: hovered ? 1.05 : 1.0
                    transformOrigin: Item.Left
                    Behavior on scale { NumberAnimation { duration: AppTheme.animFast; easing.type: Easing.OutCubic } }
                    HoverHandler {
                        id: singerNameHover
                        cursorShape: Qt.PointingHandCursor
                    }
                    TapHandler {
                        onTapped: {
                            var kw = playlistmanager ? playlistmanager.currentsingername : ""
                            if (kw !== "")
                                BasicConfig.requestSearch(kw)
                        }
                    }
                    Row {
                        id: singerNameRow
                        spacing: 28
                        Text {
                            id: singerNameText
                            text: playlistmanager ? (playlistmanager.currentsingername === "" ? "默认歌手" : playlistmanager.currentsingername) : "....."
                            font.family: AppTheme.fontFamily
                            font.pixelSize: AppTheme.fontSizeSmall
                            font.bold: true
                            color: singerNameClip.hovered ? AppTheme.accent : AppTheme.textMuted
                            Behavior on color { ColorAnimation { duration: AppTheme.animFast } }
                        }
                        Text {
                            text: singerNameText.text
                            font.family: AppTheme.fontFamily
                            font.pixelSize: AppTheme.fontSizeSmall
                            font.bold: true
                            color: singerNameClip.hovered ? AppTheme.accent : AppTheme.textMuted
                            visible: singerNameClip.overflow
                        }
                        Timer {
                            id: singerNameScroll
                            interval: 50
                            repeat: true
                            running: singerNameClip.overflow && root.appActive
                            onRunningChanged: if (running) singerNameRow.x = 0
                            onTriggered: {
                                var dur = Math.max(3000, singerNameClip.unitWidth * 40)
                                singerNameRow.x -= singerNameClip.unitWidth * interval / dur
                                if (singerNameRow.x <= -singerNameClip.unitWidth)
                                    singerNameRow.x += singerNameClip.unitWidth
                            }
                        }
                        Connections {
                            target: singerNameClip
                            function onOverflowChanged() {
                                if (!singerNameClip.overflow) singerNameRow.x = 0
                            }
                        }
                    }
                }
            }
        }

        // ========== 中间：播放控制（歌词/按钮切换）==========
        Item {
            id: lyricsControlContainer
            width: 220
            height: parent.height
            anchors.verticalCenter: parent.verticalCenter

            // ===== 控制按钮（常驻显示，不再切换歌词） =====
            Row {
                id: controlButtonsLayer
                anchors.centerIn: parent
                spacing: 16

                // 添加到「我喜欢」（已喜欢 → 红色填充心）
                Rectangle {
                    id: favBtn
                    width: 36
                    height: 36
                    radius: 18
                    color: favHandler.hovered ? AppTheme.iconButtonHover : "transparent"
                    anchors.verticalCenter: parent.verticalCenter

                    // 当前歌是否已在「我喜欢」。
                    readonly property bool isFav: playlistmanager
                                                  && playlistCollection
                                                  && playlistmanager.currentSonghash !== ""
                                                  && playlistCollection.favoriteHashes
                                                  && playlistCollection.containsHash(playlistmanager.currentSonghash)

                    Image {
                        id: favIcon
                        anchors.centerIn: parent
                        source: favBtn.isFav ? AppIcon.heartFill : AppIcon.heart
                        sourceSize: Qt.size(128, 128)
                        mipmap: true
                        width: 20
                        height: 20
                        fillMode: Image.PreserveAspectFit
                        layer.enabled: true
                        layer.effect: ColorOverlay {
                            source: favIcon
                            color: favBtn.isFav ? "#e94560" : (favHandler.hovered ? AppTheme.accent : AppTheme.iconDefault)
                        }
                    }

                    HoverHandler { id: favHandler }
                    TapHandler {
                        cursorShape: Qt.PointingHandCursor
                        onTapped: {
                            if (!playlistmanager || playlistmanager.currentIndex < 0) return;
                            playlistCollection.addToFavorite(
                                playlistmanager.currentTitle,
                                playlistmanager.currentSonghash,
                                playlistmanager.currentsingername
                            );
                        }
                    }

                    scale: favHandler.hovered ? 1.1 : 1.0
                    Behavior on scale {
                        NumberAnimation { duration: 100; easing.type: Easing.OutCubic }
                    }
                    Behavior on color {
                        ColorAnimation { duration: AppTheme.animFast }
                    }
                }

                // 上一曲
                Rectangle {
                    id: prevBtn
                    width: 36
                    height: 36
                    radius: 18
                    enabled: playlistmanager ? playlistmanager.type !== 1 : true
                    color: prevHandler.hovered ? AppTheme.iconButtonHover : "transparent"
                    anchors.verticalCenter: parent.verticalCenter

                    Image {
                        id: prevIcon
                        anchors.centerIn: parent
                        source: AppIcon.prev
                        sourceSize: Qt.size(128, 128)
                        mipmap: true
                        width: 20
                        height: 20
                        fillMode: Image.PreserveAspectFit
                        layer.enabled: true
                        layer.effect: ColorOverlay {
                            source: prevIcon
                            color: AppTheme.iconDefault
                        }
                    }

                    HoverHandler {
                        id: prevHandler
                    }
                    TapHandler {
                        cursorShape: Qt.PointingHandCursor
                        onTapped: {
                            if (playlistmanager.type === 1) return; // TOGETHER 模式禁用上一曲
                            playlistmanager.playPrevious();
                        }
                    }

                    opacity: enabled ? 1.0 : 0.3
                    Behavior on opacity {
                        NumberAnimation {
                            duration: AppTheme.animFast
                        }
                    }
                }

                // 播放/暂停（主按钮）
                Rectangle {
                    id: playPauseBtn
                    width: 48
                    height: 48
                    radius: 24
                    color: playPauseHandler.hovered ? AppTheme.accentHover : AppTheme.accent
                    anchors.verticalCenter: parent.verticalCenter

                    // 发光效果
                    Rectangle {
                        anchors.centerIn: parent
                        width: parent.width + 6
                        height: parent.height + 6
                        radius: (parent.width + 6) / 2
                        color: "transparent"
                        border.width: 2
                        border.color: AppTheme.accentGlow
                    }

                    Image {
                        id: playPauseIcon
                        anchors.centerIn: parent
                        source: playlistmanager ? (playlistmanager.isPaused ? AppIcon.playFill : AppIcon.pauseFill) : AppIcon.playFill
                        sourceSize: Qt.size(128, 128)
                        mipmap: true
                        width: 22
                        height: 22
                        fillMode: Image.PreserveAspectFit
                        layer.enabled: true
                        layer.effect: ColorOverlay {
                            source: playPauseIcon
                            color: AppTheme.iconDefault
                        }
                    }

                    HoverHandler {
                        id: playPauseHandler
                    }
                    TapHandler {
                        cursorShape: Qt.PointingHandCursor
                        onTapped: {
                            if (playlistmanager.type === 1 && playlistmanager.currentIndex < 0) return;
                            // 一起听：暂停/恢复都只影响本机（不向服务器发指令），
                            // 手动恢复时自动从房间最新进度续上
                            playlistmanager.playstop();
                        }
                    }

                    scale: playPauseHandler.hovered ? 1.05 : 1.0
                    Behavior on scale {
                        NumberAnimation {
                            duration: 100
                        }
                    }
                    Behavior on color {
                        ColorAnimation {
                            duration: AppTheme.animFast
                        }
                    }
                }

                // 下一曲
                Rectangle {
                    id: nextBtn
                    width: 36
                    height: 36
                    radius: 18
                    color: nextHandler.hovered ? AppTheme.iconButtonHover : "transparent"
                    anchors.verticalCenter: parent.verticalCenter

                    Image {
                        id: nextIcon
                        anchors.centerIn: parent
                        source: AppIcon.next
                        sourceSize: Qt.size(128, 128)
                        mipmap: true
                        width: 20
                        height: 20
                        fillMode: Image.PreserveAspectFit
                        layer.enabled: true
                        layer.effect: ColorOverlay {
                            source: nextIcon
                            color: AppTheme.iconDefault
                        }
                    }

                    HoverHandler {
                        id: nextHandler
                    }
                    TapHandler {
                        cursorShape: Qt.PointingHandCursor
                        onTapped: {
                            if (playlistmanager.type === 1) {
                                websocket.playNextTogether();
                            } else {
                                playlistmanager.playNext();
                            }
                        }
                    }

                    scale: nextHandler.hovered ? 1.1 : 1.0
                    Behavior on scale {
                        NumberAnimation {
                            duration: 100
                            easing.type: Easing.OutCubic
                        }
                    }
                    Behavior on color {
                        ColorAnimation {
                            duration: AppTheme.animFast
                        }
                    }
                }
            }

            Behavior on opacity {
                NumberAnimation {
                    duration: AppTheme.animThemeTransition
                    easing.type: Easing.OutCubic
                }
            }
        }

        // ========== 进度条（弹性宽度）==========
        Row {
            id: progressSection
            height: parent.height
            spacing: 10
            anchors.verticalCenter: parent.verticalCenter

            // 时间文字定宽（按同字体下最宽的 "00:00" 量取）：比例字体数字宽度不一
            // （"1"比"0"窄），每秒换数字时 implicitWidth 抖动会带动整条进度条左右晃
            TextMetrics {
                id: timeLabelMetrics
                font.family: AppTheme.fontFamily
                font.pixelSize: AppTheme.fontSizeCaption
                text: "00:00"
            }

            Text {
                id: currentTimeText
                text: playlistmanager ? playlistmanager.percentstr : "00:00"
                font.family: AppTheme.fontFamily
                font.pixelSize: AppTheme.fontSizeCaption
                color: "#99FFFFFF"
                anchors.verticalCenter: parent.verticalCenter
                width: timeLabelMetrics.width
                horizontalAlignment: Text.AlignRight  // 定宽盒内右对齐：文字始终贴进度条一侧
            }

            Item {
                id: progressContainer
                height: parent.height
                // 弹性填充剩余宽度：随 leftSection(贴合歌名)/歌词容器宽度动态变化，保证右端按钮始终贴右
                width: controlBar.width - leftSection.width - lyricsControlContainer.width - rightSection.width - volumeSection.width - currentTimeText.width - totalTimeText.width - 56

                // 底层轨道
                Rectangle {
                    id: progressSlider
                    anchors.centerIn: parent
                    width: parent.width
                    height: progressMouseArea.containsMouse || progressSlider.dragging ? 4 : 2
                    radius: height / 2
                    color: "#1AFFFFFF"

                    property real value: playlistmanager ? playlistmanager.percent : 0.0
                    property real dlProgress: playlistmanager ? playlistmanager.downloadProgress : 1.0
                    property bool dragging: false

                    Behavior on height {
                        NumberAnimation { duration: 200; easing.type: Easing.OutCubic }
                    }

                    MouseArea {
                        id: progressMouseArea
                        anchors.fill: parent
                        anchors.leftMargin: -8
                        anchors.rightMargin: -8
                        anchors.topMargin: -14
                        anchors.bottomMargin: -14
                        hoverEnabled: true

                        onPressed: {
                            if (playlistmanager.type === 1) return;
                            progressSlider.dragging = true;
                            updateProgress(mouseX);
                        }
                        onPositionChanged: {
                            if (playlistmanager.type === 1) return;
                            if (pressed) updateProgress(mouseX);
                        }
                        onReleased: {
                            if (progressSlider.dragging) {
                                commitProgress();
                                progressSlider.dragging = false;
                            }
                        }
                        onClicked: {
                            if (playlistmanager.type === 1) return;
                            updateProgress(mouseX);
                            commitProgress();
                        }

                        function updateProgress(mouseX) {
                            var v = Math.max(0, Math.min(1, mouseX / progressSlider.width));
                            progressFill.tempWidth = progressSlider.width * v;
                        }
                        function commitProgress() {
                            var v = progressFill.tempWidth / progressSlider.width;
                            if (!playlistmanager) return
                            if (playlistmanager.climaxPreviewing)
                                playlistmanager.setClimaxPreviewPosition(v)
                            else
                                playlistmanager.setposistion(v);
                        }
                    }

                    // 已下载进度（中间色）
                    Rectangle {
                        id: downloadFill
                        anchors.left: parent.left
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        radius: parent.radius
                        color: "#30FFFFFF"
                        width: parent.width * progressSlider.dlProgress
                        visible: progressSlider.dlProgress < 1.0
                                 && !(playlistmanager && playlistmanager.climaxPreviewing)
                    }

                    // 已播放进度
                    Rectangle {
                        id: progressFill
                        anchors.left: parent.left
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        radius: parent.radius
                        width: progressSlider.dragging ? tempWidth : parent.width * progressSlider.value
                        property real tempWidth: 0

                        gradient: Gradient {
                            orientation: Gradient.Horizontal
                            GradientStop { position: 0.0; color: "#B0FFFFFF" }
                            GradientStop { position: 1.0; color: "#FFFFFFFF" }
                        }
                    }

                    // 拖拽指示点（仅悬停/拖拽时显示）
                    Rectangle {
                        id: progressDot
                        width: 12
                        height: 12
                        radius: 6
                        color: "#FFFFFF"
                        anchors.verticalCenter: parent.verticalCenter
                        x: progressFill.width - width / 2
                        opacity: progressMouseArea.containsMouse || progressSlider.dragging ? 1 : 0
                        scale: progressMouseArea.containsMouse || progressSlider.dragging ? 1 : 0.5

                        // 柔和阴影
                        Rectangle {
                            anchors.centerIn: parent
                            width: 20
                            height: 20
                            radius: 10
                            color: "#33FFFFFF"
                        }

                        Behavior on opacity { NumberAnimation { duration: 180 } }
                        Behavior on scale { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
                    }

                    // 高潮开始点：小圆点（颜色与已播放进度一致），点击可直接跳到高潮
                    ClimaxDot {
                        color: "#B0FFFFFF"
                    }
                }
            }

            Text {
                id: totalTimeText
                text: playlistmanager ? playlistmanager.duration : "00:00"
                font.family: AppTheme.fontFamily
                font.pixelSize: AppTheme.fontSizeCaption
                color: "#99FFFFFF"
                anchors.verticalCenter: parent.verticalCenter
                width: timeLabelMetrics.width
                horizontalAlignment: Text.AlignLeft  // 定宽盒内左对齐：文字始终贴进度条一侧
            }
        }

        // ========== 音量（图标 + 滑块；进度条弹性让位）==========
        Row {
            id: volumeSection
            width: 28 + 6 + 80  // 喇叭图标 + spacing + 滑块
            height: parent.height
            spacing: 6
            anchors.verticalCenter: parent.verticalCenter

            property real lastVolume: 0.7  // mute 前的音量，点图标恢复用

            Rectangle {
                width: 28; height: 28; radius: 14
                color: volumeBtnHandler.hovered ? AppTheme.iconButtonHover : "transparent"
                anchors.verticalCenter: parent.verticalCenter
                Image {
                    id: volumeIcon
                    anchors.centerIn: parent
                    source: (playlistmanager && playlistmanager.volume > 0) ? AppIcon.volume : AppIcon.volumeMute
                    sourceSize: Qt.size(128, 128)
                    mipmap: true
                    width: 18; height: 18
                    fillMode: Image.PreserveAspectFit
                    layer.enabled: true
                    layer.effect: ColorOverlay {
                        source: volumeIcon
                        color: volumeBtnHandler.hovered ? AppTheme.iconHover : AppTheme.textMuted
                    }
                }
                HoverHandler { id: volumeBtnHandler }
                TapHandler {
                    cursorShape: Qt.PointingHandCursor
                    onTapped: {
                        if (!playlistmanager) return
                        var v = playlistmanager.volume
                        if (v > 0) {
                            volumeSection.lastVolume = v
                            playlistmanager.setVolume(0)
                        } else {
                            playlistmanager.setVolume(volumeSection.lastVolume > 0 ? volumeSection.lastVolume : 0.7)
                        }
                    }
                }
            }

            Slider {
                id: volumeSlider
                width: 80
                height: parent.height
                anchors.verticalCenter: parent.verticalCenter
                from: 0; to: 1
                value: playlistmanager ? playlistmanager.volume : 1
                onMoved: if (playlistmanager) playlistmanager.setVolume(value)

                background: Rectangle {
                    x: volumeSlider.leftPadding
                    y: volumeSlider.topPadding + volumeSlider.availableHeight / 2 - 2
                    width: volumeSlider.availableWidth
                    height: 4; radius: 2
                    color: "#1AFFFFFF"
                    Rectangle {
                        width: parent.width * volumeSlider.position
                        height: parent.height; radius: parent.radius
                        color: "#CCFFFFFF"
                    }
                }
                handle: Rectangle {
                    x: volumeSlider.leftPadding + volumeSlider.position * (volumeSlider.availableWidth - width)
                    y: volumeSlider.topPadding + volumeSlider.availableHeight / 2 - height / 2
                    width: 12; height: 12; radius: 6
                    color: AppTheme.accent
                    visible: volumeBtnHandler.hovered || volumeSlider.pressed || volumeSlider.hovered
                }
            }
        }

        // ========== 右侧：功能按钮 ==========
        Row {
            id: rightSection
            width: 144
            height: parent.height
            spacing: 4
            layoutDirection: Qt.RightToLeft
            anchors.verticalCenter: parent.verticalCenter

            // 播放列表弹窗：本地 ListModel 镜像 C++ 队列（同步函数定义在根 controlBar 上，全文档可见）
            ListModel {
                id: queueModel
            }
            Connections {
                target: playlistmanager
                function onPlaylistUpdated() { controlBar.syncQueueModel() }
                function onTogetherplaylistUpdated() { controlBar.syncQueueModel() }
                function onPlaylist_typeChanged() { controlBar.syncQueueModel() }
            }

            // 播放列表
            Rectangle {
                id: playlistBtn
                width: 32
                height: 32
                radius: 16
                color: playlistBtnHandler.hovered ? AppTheme.iconButtonHover : "transparent"
                anchors.verticalCenter: parent.verticalCenter

                Image {
                    id: playlistIcon
                    anchors.centerIn: parent
                    source: AppIcon.queue
                    sourceSize: Qt.size(128, 128)
                    mipmap: true
                    width: 16
                    height: 16
                    fillMode: Image.PreserveAspectFit
                    layer.enabled: true
                    layer.effect: ColorOverlay {
                        source: playlistIcon
                        color: playlistBtnHandler.hovered ? AppTheme.iconHover : AppTheme.textMuted
                    }
                }

                HoverHandler {
                    id: playlistBtnHandler
                }
                MouseArea {
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: playlistPopup.open()
                }

                Popup {
                    id: playlistPopup
                    x: -(320 - playlistBtn.width)

                    // 打开播放详情页时自动关闭（弹窗浮在 Overlay 层，会挡住详情页点击）
                    Connections {
                        target: root
                        function onLyricsOpenedChanged() {
                            if (root.lyricsOpened)
                                playlistPopup.close()
                        }
                    }
                    y: -420
                    width: 320
                    height: 400
                    padding: 0
                    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

                    onOpened: {
                        controlBar.syncQueueModel()
                        // 队列必含当前歌，打开即定位到正在播放
                        if (playlistmanager && playlistmanager.currentIndex >= 0
                            && playlistmanager.currentIndex < queueModel.count)
                            playlistView.positionViewAtIndex(playlistmanager.currentIndex, ListView.Center)
                    }

                    background: Rectangle {
                        radius: 12
                        color: AppTheme.bgCard
                        border.width: 1
                        border.color: AppTheme.borderDefault
                    }

                    enter: Transition {
                        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: AppTheme.animFast }
                        NumberAnimation { property: "scale"; from: 0.9; to: 1.0; duration: AppTheme.animFast; easing.type: Easing.OutCubic }
                    }
                    exit: Transition {
                        NumberAnimation { property: "opacity"; from: 1; to: 0; duration: 100 }
                        NumberAnimation { property: "scale"; from: 1.0; to: 0.9; duration: 100 }
                    }

                    Column {
                        anchors.fill: parent

                        Rectangle {
                            width: parent.width
                            height: 44
                            radius: 12
                            color: "transparent"

                            Row {
                                anchors.fill: parent
                                anchors.leftMargin: 16
                                anchors.rightMargin: 16
                                spacing: 6

                                Text {
                                    text: "播放列表"
                                    font.pixelSize: AppTheme.fontSizeBodyLg
                                    font.bold: true
                                    font.family: AppTheme.fontFamily
                                    color: AppTheme.textPrimary
                                    anchors.verticalCenter: parent.verticalCenter
                                }
                                Text {
                                    // 懒加载源歌单时直接显示真实总数（拉取过程中也是准的）；
                                    text: "(" + (playlistmanager && playlistmanager.playlistTotalCount > playlistView.count
                                                 ? playlistmanager.playlistTotalCount : playlistView.count) + ")"
                                    font.pixelSize: AppTheme.fontSizeSmall
                                    font.family: AppTheme.fontFamily
                                    color: AppTheme.textMuted
                                    anchors.verticalCenter: parent.verticalCenter
                                }

                                Item { width: parent.width - 200; height: 1 }

                                Text {
                                    text: "清空"
                                    font.pixelSize: AppTheme.fontSizeSmall
                                    font.family: AppTheme.fontFamily
                                    color: clearBtnArea.containsMouse ? AppTheme.accent : AppTheme.textMuted
                                    anchors.verticalCenter: parent.verticalCenter
                                    visible: playlistmanager && playlistmanager.type === 0

                                    MouseArea {
                                        id: clearBtnArea
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: {
                                            if (playlistmanager) playlistmanager.clearPlaylist()
                                        }
                                    }
                                }
                            }

                            // 底部分隔线
                            Rectangle {
                                anchors.bottom: parent.bottom
                                width: parent.width
                                height: 1
                                color: AppTheme.borderDefault
                            }
                        }

                        // 歌曲列表
                        ListView {
                            id: playlistView
                            width: parent.width
                            height: parent.height - 44
                            clip: true
                            spacing: 0
                            cacheBuffer: 600

                            model: queueModel

                            // 滚到底按需加载更多源数据（仅本地懒加载模式）
                            onContentYChanged: {
                                if (playlistmanager && playlistmanager.type === 0
                                    && contentHeight > height
                                    && contentY >= contentHeight - height - 120) {
                                    playlistmanager.requestMoreSourceTracks()
                                }
                            }

                            footer: Component {
                                Item {
                                    width: playlistView.width
                                    height: visible ? 32 : 0
                                    visible: playlistmanager && playlistmanager.type === 0 && playlistmanager.playlistTotalCount > 0

                                    Text {
                                        anchors.centerIn: parent
                                        font.pixelSize: AppTheme.fontSizeCaption
                                        font.family: AppTheme.fontFamily
                                        color: AppTheme.textDim
                                        text: {
                                            var loaded = playlistmanager ? playlistmanager.playlistcount : 0
                                            var total = playlistmanager ? playlistmanager.playlistTotalCount : 0
                                            return loaded >= total ? ("共 " + total + " 首")
                                                                   : ("已加载 " + loaded + " / " + total)
                                        }
                                    }
                                }
                            }

                            delegate: Rectangle {
                                width: playlistView.width
                                height: 44
                                // 防护：Popup 首次实例化时 playlistmanager 可能尚未就绪
                                readonly property int curIdx: playlistmanager ? playlistmanager.currentIndex : -1
                                readonly property bool isCurrent: index === curIdx
                                // hover/播放改为文字高亮（背景透明，渐变下无块状覆盖层）
                                color: "transparent"

                                Row {
                                    anchors.fill: parent
                                    anchors.leftMargin: 14
                                    anchors.rightMargin: 14
                                    spacing: 8

                                    // 序号或播放指示（当前行显示动态图，与全站一致）
                                    Text {
                                        width: 24
                                        height: parent.height
                                        text: (index + 1)
                                        font.pixelSize: 12
                                        font.family: AppTheme.fontFamily
                                        color: AppTheme.textMuted
                                        verticalAlignment: Text.AlignVCenter
                                        horizontalAlignment: Text.AlignHCenter
                                        visible: !isCurrent
                                    }

                                    // 用与序号同宽的槽位容器承载动图，避免 Row 内直接加 anchors 把动图甩到行中间
                                    Item {
                                        width: 24
                                        height: parent.height
                                        visible: isCurrent

                                        NowPlayingIndicator {
                                            anchors.centerIn: parent
                                            width: 16
                                            height: 16
                                            playing: playlistmanager ? !playlistmanager.isPaused : true
                                        }
                                    }

                                    Column {
                                        width: parent.width - 24 - 50 - 24
                                        anchors.verticalCenter: parent.verticalCenter
                                        clip: true

                                        Text {
                                            text: model.title
                                            font.pixelSize: AppTheme.fontSizeBody
                                            font.family: AppTheme.fontFamily
                                            font.bold: true
                                            // hover 歌曲名高亮，当前播放行保持强调色
                                            color: (index === curIdx || songItemMA.containsMouse) ? AppTheme.accent : AppTheme.textSongTitle
                                            elide: Text.ElideRight
                                            width: parent.width
                                        }
                                        Text {
                                            text: model.singername
                                            font.pixelSize: AppTheme.fontSizeXs
                                            font.family: AppTheme.fontFamily
                                            font.bold: true
                                            color: AppTheme.textMuted
                                            elide: Text.ElideRight
                                            width: parent.width
                                        }
                                    }

                                    Text {
                                        text: {
                                            var d = model.duration
                                            if (d.indexOf(":") >= 0) return d
                                            var sec = parseInt(d) || 0
                                            var m = Math.floor(sec / 60)
                                            var s = sec % 60
                                            return m + ":" + (s < 10 ? "0" : "") + s
                                        }
                                        font.pixelSize: AppTheme.fontSizeCaption
                                        font.family: AppTheme.fontFamily
                                        color: AppTheme.textDim
                                        anchors.verticalCenter: parent.verticalCenter
                                    }

                                    // 删除按钮（仅本地模式）
                                    Rectangle {
                                        width: 24
                                        height: 24
                                        radius: 12
                                        color: delBtnMA.containsMouse ? AppTheme.bgCardHover : "transparent"
                                        anchors.verticalCenter: parent.verticalCenter
                                        visible: playlistmanager && playlistmanager.type === 0

                                        Text {
                                            anchors.centerIn: parent
                                            text: "×"
                                            font.pixelSize: AppTheme.fontSizeBodyLg
                                            color: delBtnMA.containsMouse ? AppTheme.accent : AppTheme.textMuted
                                        }

                                        MouseArea {
                                            id: delBtnMA
                                            anchors.fill: parent
                                            hoverEnabled: true
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: {
                                                if (playlistmanager) playlistmanager.removeSong(index)
                                            }
                                        }
                                    }
                                }

                                MouseArea {
                                    id: songItemMA
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: {
                                        if (playlistmanager) playlistmanager.playSongbyindex(index)
                                    }
                                }
                            }
                        }
                    }

                    // 右下角浮动「定位到正在播放」按钮
                    LocateCurrentButton {
                        target: playlistView
                        currentSongIndex: playlistmanager ? playlistmanager.currentIndex : -1
                        anchors.right: parent.right
                        anchors.rightMargin: 12
                        anchors.bottom: parent.bottom
                        anchors.bottomMargin: 12
                        z: 10
                    }
                }

                Behavior on color {
                    ColorAnimation {
                        duration: AppTheme.animFast
                    }
                }
            }

            // 音质（自动/标准/高品/无损）：点击弹菜单选择，选择持久化
            Rectangle {
                id: qualityBtn
                width: 32
                height: 32
                radius: 16
                color: qualityBtnHandler.hovered ? AppTheme.iconButtonHover : "transparent"
                anchors.verticalCenter: parent.verticalCenter

                Image {
                    id: qualityIcon
                    anchors.centerIn: parent
                    source: AppIcon.musicNotes
                    sourceSize: Qt.size(128, 128)
                    mipmap: true
                    width: 16
                    height: 16
                    fillMode: Image.PreserveAspectFit
                    layer.enabled: true
                    layer.effect: ColorOverlay {
                        source: qualityIcon
                        color: (playlistmanager && playlistmanager.quality !== 0)
                               ? AppTheme.accent
                               : (qualityBtnHandler.hovered ? AppTheme.iconHover : AppTheme.textMuted)
                    }
                }

                HoverHandler { id: qualityBtnHandler }
                MouseArea {
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: qualityPopup.open()
                }

                Popup {
                    id: qualityPopup
                    x: -(160 - qualityBtn.width)
                    y: -210
                    width: 160
                    height: 4 * 44 + 10
                    padding: 0
                    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

                    background: Rectangle {
                        radius: 12
                        color: AppTheme.bgCard
                        border.width: 1
                        border.color: AppTheme.borderDefault
                    }

                    enter: Transition {
                        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: AppTheme.animFast }
                        NumberAnimation { property: "scale"; from: 0.9; to: 1.0; duration: AppTheme.animFast; easing.type: Easing.OutCubic }
                    }
                    exit: Transition {
                        NumberAnimation { property: "opacity"; from: 1; to: 0; duration: 100 }
                        NumberAnimation { property: "scale"; from: 1.0; to: 0.9; duration: 100 }
                    }

                    Column {
                        anchors.fill: parent
                        Repeater {
                            model: ["自动音质", "标准音质", "高品音质", "无损音质"]
                            Rectangle {
                                width: parent.width
                                height: 44
                                radius: 8
                                color: qOptHover.hovered ? AppTheme.iconButtonHover : "transparent"

                                Text {
                                    anchors.left: parent.left
                                    anchors.leftMargin: 14
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: modelData
                                    font.family: AppTheme.fontFamily
                                    font.pixelSize: AppTheme.fontSizeBody
                                    color: index === (playlistmanager ? playlistmanager.quality : 0) ? AppTheme.accent : AppTheme.textPrimary
                                    font.bold: index === (playlistmanager ? playlistmanager.quality : 0)
                                }
                                Image {
                                    id: checkIco
                                    anchors.right: parent.right
                                    anchors.rightMargin: 12
                                    anchors.verticalCenter: parent.verticalCenter
                                    source: AppIcon.check
                                    sourceSize: Qt.size(64, 64)
                                    width: 14
                                    height: 14
                                    visible: index === (playlistmanager ? playlistmanager.quality : 0)
                                    layer.enabled: true
                                    layer.effect: ColorOverlay {
                                        source: checkIco
                                        color: AppTheme.accent
                                    }
                                }
                                HoverHandler { id: qOptHover; cursorShape: Qt.PointingHandCursor }
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: {
                                        if (playlistmanager) playlistmanager.setQuality(index)
                                        qualityPopup.close()
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // 歌词：点一下弹出小菜单，桌面歌词、任务栏歌词各自一个开关（都持久化）
            Rectangle {
                id: lyricsBtn
                width: 32
                height: 32
                radius: 16
                color: lyricsBtnHandler.hovered ? AppTheme.iconButtonHover : "transparent"
                anchors.verticalCenter: parent.verticalCenter
                // 任一种歌词开着，图标就高亮
                readonly property bool anyLyricsOn: !!lyricsConfig
                                                    && (lyricsConfig.enabled
                                                        || (lyricsConfig.taskbarEnabled && !!taskbarLyrics && taskbarLyrics.available))

                Image {
                    id: lyricsIcon
                    anchors.centerIn: parent
                    source: AppIcon.lyrics
                    sourceSize: Qt.size(128, 128)
                    mipmap: true
                    width: 16
                    height: 16
                    fillMode: Image.PreserveAspectFit
                    layer.enabled: true
                    layer.effect: ColorOverlay {
                        source: lyricsIcon
                        color: lyricsBtn.anyLyricsOn ? AppTheme.accent : (lyricsBtnHandler.hovered ? AppTheme.iconHover : AppTheme.textMuted)
                    }
                }

                HoverHandler {
                    id: lyricsBtnHandler
                }
                TapHandler {
                    // 按下就独占这次点击：不然下面的页面（比如歌曲行）也会同时收到这次点击
                    gesturePolicy: TapHandler.WithinBounds
                    cursorShape: Qt.PointingHandCursor
                    onTapped: {
                        if (lyricsMenuPopup.visible)
                            lyricsMenuPopup.close()
                        else
                            lyricsMenuPopup.open()
                    }
                }

                Behavior on color {
                    ColorAnimation {
                        duration: AppTheme.animFast
                    }
                }

                Popup {
                    id: lyricsMenuPopup
                    // 弹在按钮正上方，右缘和按钮右缘对齐
                    x: lyricsBtn.width - width
                    y: -height - 10
                    width: 196
                    padding: 8
                    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

                    background: Rectangle {
                        radius: 12
                        color: AppTheme.bgCard
                        border.width: 1
                        border.color: AppTheme.borderDefault
                        // 菜单自己的范围里（包括四周的留白）按下要被接住，不能漏给下面的页面
                        MouseArea {
                            anchors.fill: parent
                        }
                    }

                    enter: Transition {
                        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: AppTheme.animFast }
                        NumberAnimation { property: "scale"; from: 0.9; to: 1.0; duration: AppTheme.animFast; easing.type: Easing.OutCubic }
                    }
                    exit: Transition {
                        NumberAnimation { property: "opacity"; from: 1; to: 0; duration: 100 }
                        NumberAnimation { property: "scale"; from: 1.0; to: 0.9; duration: 100 }
                    }

                    contentItem: Column {
                        spacing: 2
                        Repeater {
                            // 任务栏歌词只在当前任务栏能显示时才列出来（macOS 上它叫菜单栏歌词）
                            model: (!!taskbarLyrics && taskbarLyrics.available) ? ["桌面歌词", Qt.platform.os === "osx" ? "菜单栏歌词" : "任务栏歌词"] : ["桌面歌词"]
                            Item {
                                id: lyricMenuRow
                                readonly property bool on: !!lyricsConfig && (index === 0 ? lyricsConfig.enabled : lyricsConfig.taskbarEnabled)
                                width: lyricsMenuPopup.width - lyricsMenuPopup.padding * 2
                                height: 40

                                Text {
                                    anchors.left: parent.left
                                    anchors.leftMargin: 8
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: modelData
                                    color: lyricMenuRow.on ? AppTheme.textPrimary : AppTheme.textSecondary
                                    font.pixelSize: AppTheme.fontSizeBody
                                    font.family: AppTheme.fontFamily
                                    Behavior on color { ColorAnimation { duration: AppTheme.animFast } }
                                }
                                Rectangle {
                                    anchors.right: parent.right
                                    anchors.rightMargin: 4
                                    anchors.verticalCenter: parent.verticalCenter
                                    width: 38
                                    height: 22
                                    radius: 11
                                    color: lyricMenuRow.on ? AppTheme.accent : Qt.rgba(1, 1, 1, 0.14)
                                    Behavior on color { ColorAnimation { duration: AppTheme.animFast } }
                                    Rectangle {
                                        x: lyricMenuRow.on ? parent.width - width - 3 : 3
                                        y: 3
                                        width: 16
                                        height: 16
                                        radius: 8
                                        color: "white"
                                        Behavior on x {
                                            NumberAnimation { duration: 200; easing.type: Easing.OutBack; easing.overshoot: 1.35 }
                                        }
                                    }
                                }
                                // 用 MouseArea 接点击（不用 TapHandler）：MouseArea 一按下就独占这次点击，
                                // 不会同时漏给菜单下面的歌曲行
                                MouseArea {
                                    anchors.fill: parent
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: {
                                        if (!lyricsConfig) return
                                        if (index === 0)
                                            lyricsConfig.enabled = !lyricsConfig.enabled
                                        else
                                            lyricsConfig.taskbarEnabled = !lyricsConfig.taskbarEnabled
                                        lyricsConfig.saveConfig()
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // 播放模式（顺序/单曲循环/随机）：点击循环切换（放桌面歌词左边）
            Rectangle {
                id: modeBtn
                width: 32
                height: 32
                radius: 16
                enabled: playlistmanager ? playlistmanager.type !== 1 : true
                color: modeBtnHandler.hovered ? AppTheme.iconButtonHover : "transparent"
                anchors.verticalCenter: parent.verticalCenter

                Image {
                    id: modeIcon
                    anchors.centerIn: parent
                    source: playlistmanager ? (playlistmanager.playMode === 2 ? AppIcon.playModeShuffle
                        : playlistmanager.playMode === 1 ? AppIcon.playModeRepeatOne : AppIcon.playModeOrder)
                        : AppIcon.playModeOrder
                    sourceSize: Qt.size(128, 128)
                    mipmap: true
                    width: 17
                    height: 17
                    fillMode: Image.PreserveAspectFit
                    layer.enabled: true
                    layer.effect: ColorOverlay {
                        source: modeIcon
                        color: modeBtnHandler.hovered ? AppTheme.iconHover : AppTheme.textMuted
                    }
                }

                HoverHandler { id: modeBtnHandler }
                MouseArea {
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        if (playlistmanager) playlistmanager.cyclePlayMode()
                    }
                }

                opacity: enabled ? 1.0 : 0.3
                Behavior on opacity { NumberAnimation { duration: AppTheme.animFast } }
            }
        }
    }
}
