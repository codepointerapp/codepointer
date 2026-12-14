/**
 * \file textpreview.h
 * \brief Definition of a preview widget
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#pragma once

#include <QAbstractItemModel>
#include <QDomDocument>
#include <QDomElement>
#include <QDomNode>
#include <QIcon>
#include <QStackedWidget>

class QLabel;
class QTreeView;
class QVBoxLayout;
class QPushButton;
class QNetworkAccessManager;

class QLiteHtmlWidget;
class PluginManager;

namespace pal {
class ImageViewer;
}

class TextPreview : public QStackedWidget {
  public:
    explicit TextPreview(QWidget *p);
    enum PreviewType {
        Markdown,
        SVG,
        XPM,
        JSON,
        XML,
        QtUI,
        // YML
        // TOML
    };

    auto previewText(const QString &filename, const QString &str, PreviewType type) -> void;
    PluginManager *manager = nullptr;

  private:
    QString fileName;
    QNetworkAccessManager *m_nam;

    QLiteHtmlWidget *markdownPreview = nullptr;
    QHash<QUrl, QByteArray> m_resourceCache;
    QSet<QUrl> m_pendingRequests;
    pal::ImageViewer *imagePreview = nullptr;
    QTreeView *treeView = nullptr;

    // QtUI preview parts
    QWidget *uiPreviewContainer = nullptr;
    QWidget *uiPreview = nullptr;
    QVBoxLayout *previewLayout = nullptr;
    QPushButton *openInDesignerButton = nullptr;
};
