include $(TOPDIR)/rules.mk

PKG_NAME:=wanguard
PKG_VERSION:=0.9.0
PKG_RELEASE:=1
PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)

include $(INCLUDE_DIR)/package.mk

define Package/wanguard
  SECTION:=net
  CATEGORY:=Network
  TITLE:=WAN connection monitor with bounded recovery
  DEPENDS:=+libubus +libubox +libblobmsg-json +libstdcpp +libgcc
endef

define Package/wanguard/description
 C++ WAN monitoring daemon, ubus API, UCI configuration and optional recovery.
endef

define Package/wanguard/conffiles
/etc/config/wanguard
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	cp -r $(CURDIR)/../src $(CURDIR)/../json $(CURDIR)/../ubus $(CURDIR)/../logger $(CURDIR)/../syslog $(CURDIR)/../signal $(CURDIR)/../uci $(CURDIR)/../common $(CURDIR)/../usage $(CURDIR)/Makefile $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(MAKE) -C $(PKG_BUILD_DIR) CXX="$(TARGET_CXX)" CXXFLAGS="$(TARGET_CXXFLAGS) -std=c++20 -Wno-unused-parameter -Wno-ignored-qualifiers" LDFLAGS="$(TARGET_LDFLAGS)" wanguardd
endef

define Package/wanguard/install
	$(INSTALL_DIR) $(1)/usr/sbin $(1)/etc/init.d $(1)/etc/config $(1)/etc/uci-defaults $(1)/usr/share/rpcd/acl.d $(1)/usr/share/wanguard
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/wanguardd $(1)/usr/sbin/
	$(INSTALL_BIN) ./files/wanguard.init $(1)/etc/init.d/wanguard
	$(INSTALL_CONF) ./files/wanguard.config $(1)/etc/config/wanguard
	$(INSTALL_DATA) ./files/50-wanguard $(1)/etc/uci-defaults/50-wanguard
	$(INSTALL_DATA) ./files/wanguard-acl.json $(1)/usr/share/rpcd/acl.d/wanguard.json
	$(INSTALL_DATA) ./files/wanguard.config $(1)/usr/share/wanguard/wanguard.config.example
endef

$(eval $(call BuildPackage,wanguard))
