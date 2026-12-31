#pragma once

#include "cmdeck/shell/system_backend.hpp"
#include "guikit/context.hpp"
#include "keel/core.h"
#include "keel/ref.h"
#include "keel/smart_ptr.h"

namespace guikit {
class MainWindow;
} // namespace guikit

namespace cmdeck::shell {

class IdePage {
public:
    explicit IdePage(IDeckSystemBackend& backend);
    ~IdePage() noexcept;

    IdePage(const IdePage&) = delete;
    IdePage& operator=(const IdePage&) = delete;

    [[nodiscard]] bool IsAvailable() const noexcept;

    void Render(guikit::Context& ui, guikit::MainWindow* win, bool dataMounted);

    bool OpenFile(
        guikit::MainWindow* win,
        bool dataMounted,
        keel::StringRef vfsOrHostPath,
        keel::u32 line = 0u,
        keel::u32 col = 1u
    );

    [[nodiscard]] bool IsInspectableDataFile(keel::StringRef vfsOrHostPath) const;

    void OpenStandaloneInspector(
        guikit::MainWindow* win,
        bool dataMounted,
        keel::StringRef vfsOrHostPath
    );

    void RenderStandaloneInspectorModal(guikit::Context& ui, guikit::MainWindow* win, bool isIdeActiveSection);

    [[nodiscard]] bool IsStandaloneInspectorOpen() const noexcept;
    [[nodiscard]] bool IsAnyModalOpen() const noexcept;

private:
    struct Impl;
    IDeckSystemBackend& m_backend;
    keel::UniquePtr<Impl> m_impl;
};

} // namespace cmdeck::shell
