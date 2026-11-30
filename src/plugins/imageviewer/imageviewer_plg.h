/**
 * \file imageviewer_plg.h
 * \brief Definition of the image viewer system  plugin
 * \author Diego Iastrubni (diegoiast@gmail.com)
 * License MIT
 * \see ImageViewer plugin
 */

#pragma once

#include "iplugin.h"

class QAction;

class ImageViewrPlugin : public IPlugin {
    Q_OBJECT
  public:
    ImageViewrPlugin();
    ~ImageViewrPlugin();

    QStringList myExtensions() override;
    int canOpenFile(const QString &fileName) override;
    qmdiClient *openFile(const QString &fileName, int line = -1, int column = -1,
                         int extra = -1) override;
};
