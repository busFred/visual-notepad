#pragma once

#include "TextFile.h"

#include <QSemaphore>

#include <atomic>
#include <memory>

// Keep the race fixtures small, but large enough to exercise background reloads.
inline constexpr qsizetype testSaveThreshold = 512 * 1024;

// Hold just the first write at a known point. An assertion that leaves the
// test early must release the worker before the document is destroyed.
class SaveGate
{
public:
    explicit SaveGate(vn::TextFile::SaveStage stage = vn::TextFile::SaveStage::BeforeEncode)
    {
        vn::TextFile::setSaveHook([state = m_state, stage](vn::TextFile::SaveStage at) {
            if (stage == at && ++state->calls == 1) {
                state->entered.release();
                // A broken wait on the window thread must fail the test
                // instead of wedging the entire suite.
                state->gate.tryAcquire(1, 30000);
            }
        });
    }

    ~SaveGate()
    {
        vn::TextFile::setSaveHook({});
        release();
    }

    bool entered() { return m_state->entered.tryAcquire(1, 10000); }
    void release() { m_state->gate.release(); }
    int calls() const { return m_state->calls; }

private:
    struct State
    {
        QSemaphore entered;
        QSemaphore gate;
        std::atomic_int calls = 0;
    };
    std::shared_ptr<State> m_state = std::make_shared<State>();
};
