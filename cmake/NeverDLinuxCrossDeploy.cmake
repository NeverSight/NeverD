# Included by the cross-compiled Linux Qt deploy scripts before Qt deploys the
# runtime. Qt leaves the deploy tool empty for cross-compiled Linux builds, so
# select Qt's generic runtime dependency deployment.
if(NOT __QT_DEPLOY_TOOL)
  set(__QT_DEPLOY_TOOL "GRD")
endif()
set(__QT_DEPLOY_I18N_CATALOGS "qtbase;qtdeclarative")
