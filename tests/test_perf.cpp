// Performance tools (Phase 11 milestone 6): the frame profile behind the
// client's overlay, and the view culling the renderer does.

#include "core/FrameProfile.h"
#include "render/Shadows.h"

#include <doctest/doctest.h>

#include <glm/gtc/matrix_transform.hpp>

#include <thread>

using namespace tg;

TEST_CASE("Frame profile: averages and worst over a window, per section")
{
    FrameProfile profile(1.0);
    CHECK(profile.Stats().empty()); // nothing until a window has passed
    for (int frame = 0; frame < 10; ++frame)
    {
        profile.Add("scene", frame == 3 ? 9.0 : 1.0);
        profile.Add("scene", 1.0); // timed twice in a frame: both count
        profile.Add("ui", 0.5);
        if (frame % 5 == 0)
        {
            profile.Add("gpu: scene", 4.0); // only now and then
        }
        profile.EndFrame(0.1);
    }
    REQUIRE(profile.Stats().size() == 3);
    CHECK(profile.Stats()[0].name == "scene"); // in the order first seen
    CHECK(profile.Fps() == doctest::Approx(10.0));
    const FrameProfile::Stat* scene = profile.Find("scene");
    REQUIRE(scene != nullptr);
    CHECK(scene->averageMs == doctest::Approx(2.8)); // (9 + 1) + 9 x (1 + 1), over 10
    CHECK(scene->worstMs == doctest::Approx(10.0));
    const FrameProfile::Stat* gpu = profile.Find("gpu: scene");
    REQUIRE(gpu != nullptr);
    CHECK(gpu->averageMs == doctest::Approx(4.0)); // over the frames it was timed, not all ten

    // A window in which a section isn't timed keeps its last figures.
    for (int frame = 0; frame < 10; ++frame)
    {
        profile.Add("scene", 2.0);
        profile.EndFrame(0.1);
    }
    REQUIRE(profile.Find("gpu: scene") != nullptr);
    CHECK(profile.Find("gpu: scene")->averageMs == doctest::Approx(4.0));
    CHECK(profile.Find("scene")->averageMs == doctest::Approx(2.0));
    CHECK(profile.Find("scene")->worstMs == doctest::Approx(2.0)); // the worst resets each window
}

TEST_CASE("Profile scopes time their own lifetime")
{
    FrameProfile profile(0.01);
    {
        const ProfileScope scope(&profile, "sleep");
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    {
        const ProfileScope none(nullptr, "nothing"); // no profile: no effect
    }
    profile.EndFrame(0.02);
    const FrameProfile::Stat* sleep = profile.Find("sleep");
    REQUIRE(sleep != nullptr);
    CHECK(sleep->averageMs >= 4.0);
    CHECK(profile.Find("nothing") == nullptr);
}

TEST_CASE("View culling: what's in front is kept, what's behind or beside is not")
{
    // A camera at the origin looking down -Z, 90 degrees across, 0.1 to 100 m.
    const glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(90.0f), 1.0f, 0.1f, 100.0f);
    const glm::mat4 view = glm::lookAtRH(glm::vec3(0.0f), glm::vec3(0, 0, -1), glm::vec3(0, 1, 0));
    const auto planes = render::ClipPlanes(proj * view);
    CHECK(render::SphereInView(planes, {0, 0, -10}, 1.0f));        // ahead
    CHECK_FALSE(render::SphereInView(planes, {0, 0, 10}, 1.0f));   // behind
    CHECK_FALSE(render::SphereInView(planes, {30, 0, -10}, 1.0f)); // well off to the side
    CHECK(render::SphereInView(planes, {10.5f, 0, -10}, 1.0f));    // just outside, but its edge is in
    CHECK_FALSE(render::SphereInView(planes, {0, 0, -120}, 5.0f)); // past the far plane
    CHECK(render::SphereInView(planes, {0, 0, 2}, 3.0f));          // around the camera
    for (const glm::vec4& p : planes)
    {
        CHECK(glm::length(glm::vec3(p)) == doctest::Approx(1.0f)); // normalized
    }
}
