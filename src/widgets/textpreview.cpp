/**
 * \file textpreview.cpp
 * \brief Definition of a preview widget
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#include <QAbstractItemModel>
#include <QBuffer>
#include <QEventLoop>
#include <QFuture>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QJsonModel.hpp>
#include <QLabel>
#include <QNetworkReply>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QSvgRenderer>
#include <QTextBrowser>
#include <QTreeView>
#include <QUiLoader>
#include <QVBoxLayout>
#include <QVector>

#include <cmark.h>
#include <pal/image-viewer.h>
#include <qlitehtmlwidget.h>

#include "GlobalCommands.hpp"
#include "pluginmanager.h"
#include "textpreview.h"
#include "xmltreemodel.h"

auto css_style = R"CSS(
/* Primary heading */
h1 {
  font-size: 2.5em;
  font-weight: 700;
  color: #2c3e50;
  margin-top: 0;
  margin-bottom: 0.5em;
  padding-bottom: 0.3em;
  border-bottom: 2px solid #eaecef;
}

/* Secondary heading */
h2 {
  font-size: 2em;
  font-weight: 600;
  color: #34495e;
  margin-top: 1.5em;
  margin-bottom: 0.5em;
  padding-bottom: 0.3em;
  border-bottom: 1px solid #eaecef;
}

/* Tertiary heading */
h3 {
  font-size: 1.5em;
  font-weight: 600;
  color: #34495e;
  margin-top: 1.5em;
  margin-bottom: 0.5em;
}
p {
  line-height: 1.6;
  color: #34495e;
}
)CSS";

TextPreview::TextPreview(QWidget *p) : QStackedWidget(p) {
    m_nam = new QNetworkAccessManager(this);
    markdownPreview = new QLiteHtmlWidget(this);
    markdownPreview->setResourceHandler([this](const QUrl &url) -> QByteArray {
        if (m_resourceCache.contains(url)) {
            return m_resourceCache.value(url);
        }

        // 2. Avoid firing duplicate requests for the same URL during a render pass
        if (!m_pendingRequests.contains(url)) {
            m_pendingRequests.insert(url);
            QNetworkReply *reply = m_nam->get(QNetworkRequest(url));
            connect(reply, &QNetworkReply::finished, this, [this, url, reply]() {
                m_pendingRequests.remove(url);
                if (reply->error() == QNetworkReply::NoError) {
                    m_resourceCache.insert(url, reply->readAll());
                    // FIXME: find a better way to re-render
                    markdownPreview->setHtml(markdownPreview->html());
                } else {
                    qDebug() << "Resource failed:" << url << reply->errorString();
                }

                reply->deleteLater();
            });
        }
        return QByteArray();
    });
    // markdownPreview->setOpenExternalLinks(true);

    imagePreview = new pal::ImageViewer(this);
    treeView = new QTreeView(this);

    uiPreviewContainer = new QWidget(this);
    previewLayout = new QVBoxLayout(uiPreviewContainer);
    uiPreview = new QLabel("placeholder", uiPreviewContainer);

    {
        auto previewLabel = new QLabel(QString("<b>%1</b>").arg(tr("UI preview")));
        openInDesignerButton = new QPushButton(tr("Open in qt designer"));
        openInDesignerButton->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);

        auto l1 = new QHBoxLayout(uiPreviewContainer);
        l1->addWidget(previewLabel);
        l1->addWidget(openInDesignerButton);

        previewLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        previewLayout->addLayout(l1);

        connect(openInDesignerButton, &QPushButton::clicked, this, [this]() {
            if (!manager) {
                qDebug() << "No manager found cannot send command to the project manager";
                return;
            }
            // The plugin manager will run this under the current kit, which
            // should let the user the option to choose Qt version if he desires
            manager->handleCommandAsync(GlobalCommands::RunQtDesigner,
                                        {{GlobalArguments::FileName, this->fileName}});
        });
    }

    {
        auto line = new QFrame(this);
        line->setFrameShape(QFrame::HLine);
        line->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        previewLayout->addWidget(line);
    }

    previewLayout->addStretch();
    previewLayout->addWidget(uiPreview);
    uiPreviewContainer->setLayout(previewLayout);

    // markdownPreview->setOpenExternalLinks(true);
    imagePreview->zoomOriginal();
    treeView->setEditTriggers(QAbstractItemView::EditTrigger::NoEditTriggers);

    addWidget(markdownPreview);
    addWidget(imagePreview);
    addWidget(treeView);
    addWidget(uiPreviewContainer);
}

auto TextPreview::previewText(const QString &filename, const QString &str, PreviewType type)
    -> void {

    this->fileName = filename;
    switch (type) {
    case Markdown: {
        auto scrollBar = markdownPreview->verticalScrollBar();
        auto scrollPosition = scrollBar->value();
        setCurrentIndex(0);

        // FIXME: we need to set the source of the document, to find images
        markdownPreview->setUrl(QUrl::fromLocalFile(filename));

        auto s = str.toStdString();
        auto markHtml =
            cmark_markdown_to_html(s.data(), s.length(), CMARK_OPT_DEFAULT | CMARK_OPT_UNSAFE);
        auto document = QString("<html><head><style>%1</style></head><body>%2</body></html>")
                            .arg(css_style, markHtml);
        markdownPreview->setHtml(document);
        free(markHtml);

        scrollBar->setValue(scrollPosition);
        break;
    }
    case SVG: {
        setCurrentIndex(1);
        QSvgRenderer renderer(str.toUtf8());
        QPixmap pixmap(renderer.defaultSize());
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        renderer.render(&painter);
        imagePreview->setImage(pixmap.toImage());
        break;
    }
    case XPM: {
        setCurrentIndex(1);
        QPixmap pixmap;
        pixmap.loadFromData(str.toUtf8());
        imagePreview->setImage(pixmap.toImage());
        break;
    }
    case JSON: {
        setCurrentIndex(2);
        auto model = new QJsonModel(this);
        if (!str.isEmpty()) {
            model->loadJson(str.toUtf8());
        }
        treeView->setModel(model);
        treeView->expandAll();
        treeView->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
        break;
    }
    case XML: {
        setCurrentIndex(2);
        auto model = new XmlTreeModel(str, this);
        treeView->setModel(model);
        treeView->expandAll();
        treeView->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
        break;
    }

    case QtUI:
        QUiLoader loader;
        auto data = str.toUtf8();
        auto buffer = QBuffer(&data);

        this->previewLayout->removeWidget(uiPreview);
        this->uiPreview->deleteLater();
        this->uiPreview = nullptr;
        buffer.open(QIODevice::ReadOnly);

        if (buffer.open(QIODevice::ReadOnly)) {
            this->uiPreview = loader.load(&buffer);
        }
        if (!uiPreview) {
            uiPreview = new QLabel(tr("Could not load UI file"));
        }
        this->previewLayout->addWidget(uiPreview);
        setCurrentIndex(3);
        break;
    }
}
