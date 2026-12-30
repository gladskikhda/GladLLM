#pragma once

#include <QQmlEngine>
#include <qqmlregistration.h>

#include "gladllm/ConnectionProbe.h"
#include "gladllm/HardwareInfo.h"
#include "gladllm/InstalledBuildsModel.h"
#include "gladllm/InstalledFilesModel.h"
#include "gladllm/LaunchParametersModel.h"
#include "gladllm/LaunchProfileStore.h"
#include "gladllm/ModelInstaller.h"
#include "gladllm/ModelQuantModel.h"
#include "gladllm/RequestParametersModel.h"
#include "gladllm/RuntimeController.h"
#include "gladllm/RuntimeInstaller.h"
#ifdef GLADLLM_HAVE_GUI
#include "gladllm/RuntimeLog.h"
#endif

namespace gladllm::qml {

struct RuntimeControllerForeign {
    Q_GADGET
    QML_FOREIGN(gladllm::RuntimeController)
    QML_NAMED_ELEMENT(RuntimeController)
    QML_UNCREATABLE("Provided by host RuntimeHost")
};

struct RuntimeInstallerForeign {
    Q_GADGET
    QML_FOREIGN(gladllm::RuntimeInstaller)
    QML_NAMED_ELEMENT(RuntimeInstaller)
    QML_UNCREATABLE("Provided by host RuntimeHost")
};

struct ModelInstallerForeign {
    Q_GADGET
    QML_FOREIGN(gladllm::ModelInstaller)
    QML_NAMED_ELEMENT(ModelInstaller)
    QML_UNCREATABLE("Provided by host RuntimeHost")
};

struct ConnectionProbeForeign {
    Q_GADGET
    QML_FOREIGN(gladllm::ConnectionProbe)
    QML_NAMED_ELEMENT(ConnectionProbe)
    QML_UNCREATABLE("Provided by host RuntimeHost")
};

struct LaunchProfileStoreForeign {
    Q_GADGET
    QML_FOREIGN(gladllm::LaunchProfileStore)
    QML_NAMED_ELEMENT(LaunchProfileStore)
    QML_UNCREATABLE("Provided by host RuntimeHost")
};

struct HardwareInfoForeign {
    Q_GADGET
    QML_FOREIGN(gladllm::HardwareInfo)
    QML_NAMED_ELEMENT(HardwareInfo)
    QML_UNCREATABLE("Provided by host RuntimeHost")
};

struct ModelQuantModelForeign {
    Q_GADGET
    QML_FOREIGN(gladllm::ModelQuantModel)
    QML_NAMED_ELEMENT(ModelQuantModel)
    QML_UNCREATABLE("Provided by ModelInstaller")
};

struct InstalledFilesModelForeign {
    Q_GADGET
    QML_FOREIGN(gladllm::InstalledFilesModel)
    QML_NAMED_ELEMENT(InstalledFilesModel)
    QML_UNCREATABLE("Provided by ModelInstaller")
};

struct InstalledBuildsModelForeign {
    Q_GADGET
    QML_FOREIGN(gladllm::InstalledBuildsModel)
    QML_NAMED_ELEMENT(InstalledBuildsModel)
    QML_UNCREATABLE("Provided by RuntimeInstaller")
};

struct LaunchParametersModelForeign {
    Q_GADGET
    QML_FOREIGN(gladllm::LaunchParametersModel)
    QML_NAMED_ELEMENT(LaunchParametersModel)
    QML_UNCREATABLE("Provided by LaunchProfileStore")
};

struct RequestParametersModelForeign {
    Q_GADGET
    QML_FOREIGN(gladllm::RequestParametersModel)
    QML_NAMED_ELEMENT(RequestParametersModel)
    QML_UNCREATABLE("Provided by RequestProfileStore")
};

#ifdef GLADLLM_HAVE_GUI
struct RuntimeLogForeign {
    Q_GADGET
    QML_FOREIGN(gladllm::RuntimeLog)
    QML_NAMED_ELEMENT(RuntimeLog)
    QML_UNCREATABLE("Provided by host RuntimeHost")
};
#endif

}  // namespace gladllm::qml
