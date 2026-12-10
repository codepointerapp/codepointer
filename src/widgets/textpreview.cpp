/**
 * \file textpreview.cpp
 * \brief Definition of a preview widget
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#include <QAbstractItemModel>
#include <QBuffer>
#include <QFuture>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QJsonModel.hpp>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QSvgRenderer>
#include <QTextBrowser>
#include <QTreeView>
#include <QUiLoader>
#include <QVBoxLayout>
#include <QVector>
#include <pal/image-viewer.h>

#include "GlobalCommands.hpp"
#include "pluginmanager.h"
#include "textpreview.h"
#include "xmltreemodel.h"

TextPreview::TextPreview(QWidget *p) : QStackedWidget(p) {
    markdownPreview = new QTextBrowser(this);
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

    markdownPreview->setOpenExternalLinks(true);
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
        markdownPreview->setSource(filename, QTextDocument::MarkdownResource);
        markdownPreview->setMarkdown(str);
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
