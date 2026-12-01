import QtQuick 2.15
import Qt5Compat.GraphicalEffects

// 右键菜单单项：图标 + 文字 + hover 高亮
Item {
    id: root
    property string text: ""
    property string iconSource: ""
    property bool danger: false
    signal clicked()

    width: parent ? parent.width : 0
    height: 34

    Rectangle {
        anchors.fill: parent
        radius: 6
        color: hover.hovered ? (root.danger ? "#33FF6B6B" : AppTheme.bgNavHover) : "transparent"
        Behavior on color { ColorAnimation { duration: AppTheme.animFast } }

        Row {
            anchors.left: parent.left
            anchors.leftMargin: 10
            anchors.verticalCenter: parent.verticalCenter
            spacing: 9

            Image {
                width: 14
                height: 14
                source: root.iconSource
                sourceSize: Qt.size(56, 56)
                fillMode: Image.PreserveAspectFit
                smooth: true
                layer.enabled: true
                layer.effect: ColorOverlay {
                    color: root.danger ? AppTheme.errorColor
                                       : (hover.hovered ? AppTheme.textPrimary : AppTheme.textSecondary)
                }
            }

            Text {
                text: root.text
                color: root.danger ? AppTheme.errorColor
                                   : (hover.hovered ? AppTheme.textPrimary : AppTheme.textSecondary)
                font.pixelSize: AppTheme.fontSizeSmall
                font.family: AppTheme.fontFamily
            }
        }
    }

    HoverHandler { id: hover }
    TapHandler {
        // 按下就独占这次点击。默认策略下按下不独占，同一次点击会漏给菜单下面的歌曲行
        //（单击播放的页面上，点一下菜单项会顺手播了压在下面的歌）
        gesturePolicy: TapHandler.WithinBounds
        cursorShape: Qt.PointingHandCursor
        onTapped: root.clicked()
    }
}
