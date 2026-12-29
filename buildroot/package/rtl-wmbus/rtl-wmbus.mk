################################################################################
#
# rtl-wmbus
#
################################################################################

RTL_WMBUS_VERSION = 1.3.1
RTL_WMBUS_SITE = $(call github,xaelsouth,rtl-wmbus,$(RTL_WMBUS_VERSION))
RTL_WMBUS_LICENSE = BSD-2-Clause
RTL_WMBUS_LICENSE_FILES = LICENSE

# The Makefile takes the version from git, but the tarball has no .git:
# give it the version and keep git out (BRANCH= and CHANGES=).
RTL_WMBUS_MAKE_OPTS = \
	CC="$(TARGET_CC)" \
	CFLAGS="$(TARGET_CFLAGS)" \
	LIB="$(TARGET_LDFLAGS) -lm" \
	TAG=$(RTL_WMBUS_VERSION) \
	COMMIT_HASH=$(RTL_WMBUS_VERSION) \
	BRANCH= \
	CHANGES=

define RTL_WMBUS_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) $(RTL_WMBUS_MAKE_OPTS) release
endef

define RTL_WMBUS_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/build/rtl_wmbus $(TARGET_DIR)/usr/bin/rtl_wmbus
endef

$(eval $(generic-package))
