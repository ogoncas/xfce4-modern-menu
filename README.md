# xfce4-modern-menu

Gerar o .deb:   dpkg-buildpackage -us -uc -b      (o .deb sai na pasta acima)
Dependências:   sudo apt install build-essential debhelper fakeroot pkg-config libgtk-3-dev libxfce4panel-2.0-dev
Nova versão:    dch -v 1.0.1 "o que mudou"   (ou edite debian/changelog)
