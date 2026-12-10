/**
 * \file textpreview.cpp
 * \brief Definition of a a preview widget
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#include "textpreview.h"
#include "xmltreemodel.h"

#include <QAbstractItemModel>
#include <QBuffer>
#include <QHeaderView>
#include <QJsonModel.hpp>
#include <QLabel>
#include <QPainter>
#include <QScrollBar>
#include <QSvgRenderer>
#include <QTextBrowser>
#include <QTreeView>
#include <QUiLoader>
#include <QVector>
#include <pal/image-viewer.h>

TextPreview::TextPreview(QWidget *p) : QStackedWidget(p) {
    markdownPreview = new QTextBrowser(this);
    imagePreview = new pal::ImageViewer(this);
    treeView = new QTreeView(this);
    uiPreview = new QWidget(this);

    markdownPreview->setOpenExternalLinks(true);
    imagePreview->zoomOriginal();
    treeView->setEditTriggers(QAbstractItemView::EditTrigger::NoEditTriggers);

    addWidget(markdownPreview);
    addWidget(imagePreview);
    addWidget(treeView);
    addWidget(uiPreview);
}

auto TextPreview::previewText(const QString &filename, const QString &str, PreviewType type)
    -> void {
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

        this->removeWidget(uiPreview);
        this->uiPreview = nullptr;
        buffer.open(QIODevice::ReadOnly);

        if (buffer.open(QIODevice::ReadOnly)) {
            uiPreview = loader.load(&buffer, this);
        }
        if (!uiPreview) {
            uiPreview = new QLabel("Could not load UI file");
        }
        this->addWidget(uiPreview);
        setCurrentIndex(3);
        break;
    }
}
