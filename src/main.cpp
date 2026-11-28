#include "core/Project.h"
#include "engine/Engine.h"
#include "ui/App.h"

int main() {
    mxr::Project project;
    mxr::Engine engine(project);
    engine.start();

    mxr::App app(project, engine);
    return app.run();
}
