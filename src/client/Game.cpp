#include "client/Game.h"

#include "core/Log.h"
#include "core/Paths.h"

#include <SDL3/SDL.h>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace tg::client {

namespace {

constexpr float kMouseSensitivity = 0.0025f; // radians per pixel
constexpr float kMinPitch = glm::radians(-10.0f);
constexpr float kMaxPitch = glm::radians(30.0f);
constexpr float kFovY = glm::radians(70.0f);

float wrapAngle(float a)
{
    a = std::fmod(a + glm::pi<float>(), glm::two_pi<float>());
    if (a < 0.0f)
        a += glm::two_pi<float>();
    return a - glm::pi<float>();
}

float lerpAngle(float a, float b, float t)
{
    return a + wrapAngle(b - a) * t;
}

glm::vec4 materialColor(const std::string& material)
{
    if (material == "wall")
        return {0.58f, 0.58f, 0.62f, 1.0f};
    if (material == "target")
        return {0.80f, 0.24f, 0.18f, 1.0f};
    return {0.66f, 0.55f, 0.40f, 1.0f};
}

glm::mat4 boxMatrix(const sim::CollisionBox& box)
{
    glm::mat4 m = glm::translate(glm::mat4(1.0f), box.center());
    m = glm::rotate(m, box.yaw, glm::vec3(0, 1, 0));
    return glm::scale(m, box.half * 2.0f);
}

template <class T>
const T* findById(const std::vector<T>& items, std::uint32_t id)
{
    for (const T& item : items)
        if (item.id == id)
            return &item;
    return nullptr;
}

} // namespace

bool Game::init(SDL_Window* window, const GameOptions& options, std::string* error)
{
    m_window = window;
    m_options = options;

    const auto dataDir = findDataDir();
    if (!dataDir) {
        *error = "data/ directory not found (set TANKGAME_DATA)";
        return false;
    }
    auto defs = sim::loadDefs(*dataDir, error);
    if (!defs)
        return false;
    m_defs = std::move(*defs);

    std::filesystem::path mapPath = options.map;
    if (!mapPath.has_extension())
        mapPath = *dataDir / "maps" / (options.map + ".json");
    const auto map = sim::loadMapFile(mapPath, error);
    if (!map)
        return false;

    const std::filesystem::path shaderDir = std::filesystem::path(SDL_GetBasePath()) / "shaders";
    if (!m_renderer.init(window, shaderDir, error))
        return false;
    m_cube = m_renderer.createMesh(render::makeCube());
    m_ground = m_renderer.createMesh(render::makeGroundPlane(std::max(map->size.x, map->size.y) * 2.0f));

    for (const auto& [id, chassis] : m_defs.chassis) {
        auto model = render::loadModel(m_renderer, *dataDir / chassis.model, error);
        if (!model)
            return false;
        TankVisual visual{std::move(*model)};
        visual.turretNode = visual.model.findNode("turret");
        visual.barrelNode = visual.model.findNode("barrel");
        m_tankVisuals.emplace(id, std::move(visual));
    }

    m_world = std::make_unique<sim::World>(m_defs, *map);
    m_playerId = m_world->addTank(options.chassis, options.weapon);
    if (m_playerId == 0) {
        *error = "unknown chassis '" + options.chassis + "' or weapon '" + options.weapon + "'";
        return false;
    }
    m_aimYaw = m_world->findTank(m_playerId)->aimYaw;
    m_targetFlash.assign(m_world->targets().size(), 0.0f);
    m_prevTanks = m_world->tanks();
    m_prevProjectiles = m_world->projectiles();

    TG_INFO("map '{}' by {}: {} solids, {} targets", map->name, map->author, m_world->solids().size(),
            m_world->targets().size());
    TG_INFO("controls: WASD drive, mouse aim, left click fire, space jump (debug), Esc release mouse");
    // Autopilot leaves the mouse alone so it can run while you use other windows.
    if (!options.autopilot)
        setMouseCaptured(true);
    return true;
}

void Game::setMouseCaptured(bool captured)
{
    m_mouseCaptured = captured;
    SDL_SetWindowRelativeMouseMode(m_window, captured);
}

void Game::handleEvent(const SDL_Event& event)
{
    switch (event.type) {
    case SDL_EVENT_QUIT:
        m_quit = true;
        break;
    case SDL_EVENT_KEY_DOWN:
        if (event.key.key == SDLK_ESCAPE)
            setMouseCaptured(false);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (!m_mouseCaptured && !m_options.autopilot)
            setMouseCaptured(true);
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        setMouseCaptured(false);
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (m_mouseCaptured) {
            m_aimYaw = wrapAngle(m_aimYaw - event.motion.xrel * kMouseSensitivity);
            m_aimPitch = std::clamp(m_aimPitch - event.motion.yrel * kMouseSensitivity, kMinPitch, kMaxPitch);
        }
        break;
    default:
        break;
    }
}

sim::TankInput Game::sampleInput()
{
    sim::TankInput input;
    input.aimYaw = m_aimYaw;
    input.aimPitch = m_aimPitch;

    if (m_options.autopilot) {
        input.forward = 0.6f;
        input.turn = 0.25f;
        m_aimYaw = wrapAngle(m_aimYaw + 0.004f);
        input.fire = true;
        return input;
    }
    if (!m_mouseCaptured)
        return input;

    const bool* keys = SDL_GetKeyboardState(nullptr);
    input.forward = (keys[SDL_SCANCODE_W] || keys[SDL_SCANCODE_UP] ? 1.0f : 0.0f) -
                    (keys[SDL_SCANCODE_S] || keys[SDL_SCANCODE_DOWN] ? 1.0f : 0.0f);
    input.turn = (keys[SDL_SCANCODE_A] || keys[SDL_SCANCODE_LEFT] ? 1.0f : 0.0f) -
                 (keys[SDL_SCANCODE_D] || keys[SDL_SCANCODE_RIGHT] ? 1.0f : 0.0f);
    input.jump = keys[SDL_SCANCODE_SPACE];
    input.fire = (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_LMASK) != 0;
    return input;
}

void Game::consumeEvents()
{
    for (const sim::SimEvent& e : m_world->events()) {
        switch (e.type) {
        case sim::SimEvent::Type::ShotFired:
            m_effects.push_back({e.position, {1.0f, 0.85f, 0.4f, 1.0f}, 0.5f, 0.0f, 0.08f});
            break;
        case sim::SimEvent::Type::ProjectileHit:
            m_effects.push_back({e.position, {1.0f, 0.6f, 0.2f, 1.0f}, 1.2f, 0.0f, 0.25f});
            break;
        case sim::SimEvent::Type::TargetDamaged:
            if (e.index < m_targetFlash.size())
                m_targetFlash[e.index] = 0.12f;
            if (e.b == m_playerId)
                m_hitMarker = 0.15f;
            break;
        case sim::SimEvent::Type::TargetDestroyed:
            m_effects.push_back({e.position, {1.0f, 0.4f, 0.1f, 1.0f}, 4.0f, 0.0f, 0.5f});
            break;
        case sim::SimEvent::Type::TankDamaged:
            if (e.b == m_playerId)
                m_hitMarker = 0.15f;
            break;
        case sim::SimEvent::Type::TankDestroyed:
            m_effects.push_back({e.position, {1.0f, 0.4f, 0.1f, 1.0f}, 6.0f, 0.0f, 0.6f});
            break;
        default:
            break;
        }
    }
}

bool Game::frame(double elapsedSeconds)
{
    const float dt = static_cast<float>(elapsedSeconds);
    m_time += dt;

    const int ticks = m_clock.advance(elapsedSeconds);
    const float step = static_cast<float>(m_clock.stepSeconds());
    for (int i = 0; i < ticks; ++i) {
        m_prevTanks = m_world->tanks();
        m_prevProjectiles = m_world->projectiles();
        m_world->setInput(m_playerId, sampleInput());
        m_world->step(step);
        consumeEvents();
    }

    m_hitMarker = std::max(0.0f, m_hitMarker - dt);
    for (float& f : m_targetFlash)
        f = std::max(0.0f, f - dt);
    for (Effect& fx : m_effects)
        fx.age += dt;
    std::erase_if(m_effects, [](const Effect& fx) { return fx.age >= fx.duration; });

    draw(static_cast<float>(m_clock.alpha()));
    return m_renderer.render(m_lastViewProj, m_lastCameraPos);
}

void Game::draw(float alpha)
{
    const sim::Tank* player = m_world->findTank(m_playerId);
    const sim::Tank* playerPrev = findById(m_prevTanks, m_playerId);
    if (!player)
        return;

    // Interpolated player position for the camera.
    sim::Tank view = *player;
    if (playerPrev) {
        view.position = glm::mix(playerPrev->position, player->position, alpha);
        view.hullYaw = lerpAngle(playerPrev->hullYaw, player->hullYaw, alpha);
    }
    // Aim uses the latest mouse input for responsiveness.
    view.aimYaw = m_aimYaw;
    view.aimPitch = std::clamp(m_aimPitch, kMinPitch, kMaxPitch);

    // Third-person camera behind the turret, pulled in if a wall is in the way.
    const glm::vec3 pivot = view.turretPivot();
    const glm::vec3 camDir = sim::directionFromYawPitch(view.aimYaw, view.aimPitch * 0.6f - 0.2f);
    const glm::vec3 lift{0.0f, 1.2f, 0.0f};
    float camDistance = 4.0f + view.chassis->hitbox.z * 1.6f;
    camDistance = std::min(camDistance, m_world->raycast(pivot + lift, -camDir, camDistance, m_playerId) - 0.4f);
    glm::vec3 camPos = pivot + lift - camDir * std::max(camDistance, 1.0f);
    camPos.y = std::max(camPos.y, 0.4f);

    const glm::ivec2 px = m_renderer.pixelSize();
    const float aspect = px.y > 0 ? static_cast<float>(px.x) / static_cast<float>(px.y) : 16.0f / 9.0f;
    const glm::mat4 proj = glm::perspectiveRH_ZO(kFovY, aspect, 0.1f, 800.0f);
    const glm::mat4 viewMat = glm::lookAtRH(camPos, camPos + camDir, glm::vec3(0, 1, 0));
    m_lastViewProj = proj * viewMat;
    m_lastCameraPos = camPos;

    // Ground and map geometry (auto-repeating grid material).
    m_renderer.drawMesh(m_ground, glm::mat4(1.0f), {0.47f, 0.50f, 0.42f, 1.0f}, render::Material::Grid, 4.0f);
    for (const sim::SolidBox& s : m_world->solids())
        m_renderer.drawMesh(m_cube, boxMatrix(s.box), materialColor(s.material), render::Material::Grid,
                            s.material == "wall" ? 2.0f : 1.0f);
    const auto& targets = m_world->targets();
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const sim::Target& t = targets[i];
        if (!t.alive)
            continue;
        const float health = t.hitPoints / t.maxHitPoints;
        glm::vec4 color = materialColor("target") * glm::vec4(glm::vec3(0.5f + 0.5f * health), 1.0f);
        if (m_targetFlash[i] > 0.0f)
            color = {1.0f, 1.0f, 1.0f, 1.0f};
        m_renderer.drawMesh(m_cube, boxMatrix(t.box), color, render::Material::Grid, 0.5f);
    }

    // Tanks.
    for (const sim::Tank& tank : m_world->tanks()) {
        if (!tank.alive)
            continue;
        sim::Tank t = tank.id == m_playerId ? view : tank;
        if (tank.id != m_playerId) {
            if (const sim::Tank* prev = findById(m_prevTanks, tank.id)) {
                t.position = glm::mix(prev->position, tank.position, alpha);
                t.hullYaw = lerpAngle(prev->hullYaw, tank.hullYaw, alpha);
                t.aimYaw = lerpAngle(prev->aimYaw, tank.aimYaw, alpha);
                t.aimPitch = glm::mix(prev->aimPitch, tank.aimPitch, alpha);
            }
        }
        const auto visual = m_tankVisuals.find(t.chassis->id);
        if (visual == m_tankVisuals.end())
            continue;
        glm::mat4 root = glm::translate(glm::mat4(1.0f), t.position);
        root = glm::rotate(root, t.hullYaw, glm::vec3(0, 1, 0));
        const render::NodePose poses[] = {
            {visual->second.turretNode, glm::rotate(glm::mat4(1.0f), t.aimYaw - t.hullYaw, glm::vec3(0, 1, 0))},
            {visual->second.barrelNode, glm::rotate(glm::mat4(1.0f), -t.aimPitch, glm::vec3(1, 0, 0))},
        };
        render::drawModel(m_renderer, visual->second.model, root, poses);
    }

    // Projectiles and effects (unlit).
    for (const sim::Projectile& p : m_world->projectiles()) {
        glm::vec3 pos = p.position;
        if (const sim::Projectile* prev = findById(m_prevProjectiles, p.id))
            pos = glm::mix(prev->position, p.position, alpha);
        const glm::mat4 m = glm::scale(glm::translate(glm::mat4(1.0f), pos), glm::vec3(p.radius * 2.5f));
        m_renderer.drawMesh(m_cube, m, {0.6f, 1.0f, 1.0f, 1.0f}, render::Material::Unlit);
    }
    for (const Effect& fx : m_effects) {
        const float t = fx.age / fx.duration;
        const glm::mat4 m = glm::scale(glm::translate(glm::mat4(1.0f), fx.position), glm::vec3(fx.size * (0.4f + t)));
        m_renderer.drawMesh(m_cube, m, glm::mix(fx.color, glm::vec4(0.3f, 0.3f, 0.3f, 1.0f), t),
                            render::Material::Unlit);
    }

    // Where the barrel is actually pointing (may differ from screen centre).
    const glm::vec3 muzzle = view.muzzle();
    const glm::vec3 aimDir = view.aimDirection();
    const glm::vec3 aimPoint = muzzle + aimDir * m_world->raycast(muzzle, aimDir, 300.0f, m_playerId);
    drawHud(m_lastViewProj, *player, aimPoint);
}

void Game::drawHud(const glm::mat4& viewProj, const sim::Tank& player, glm::vec3 aimPoint)
{
    const glm::vec2 size = glm::vec2(m_renderer.pixelSize());
    const float scale = std::max(1.0f, size.y / 720.0f);

    // Crosshair at the projected aim point.
    const glm::vec4 clip = viewProj * glm::vec4(aimPoint, 1.0f);
    if (clip.w > 0.0f && player.alive) {
        const glm::vec2 ndc = glm::vec2(clip) / clip.w;
        const glm::vec2 c{(ndc.x * 0.5f + 0.5f) * size.x, (0.5f - ndc.y * 0.5f) * size.y};
        const glm::vec4 color = m_hitMarker > 0.0f ? glm::vec4(1.0f, 0.25f, 0.2f, 1.0f) : glm::vec4(1.0f, 1.0f, 1.0f, 0.9f);
        const float gap = 5.0f * scale, len = 9.0f * scale, w = 1.5f * scale;
        m_renderer.drawRect({c.x - gap - len, c.y - w}, {c.x - gap, c.y + w}, color);
        m_renderer.drawRect({c.x + gap, c.y - w}, {c.x + gap + len, c.y + w}, color);
        m_renderer.drawRect({c.x - w, c.y - gap - len}, {c.x + w, c.y - gap}, color);
        m_renderer.drawRect({c.x - w, c.y + gap}, {c.x + w, c.y + gap + len}, color);
    }

    // Hit points and capacitor bars, bottom left.
    const float barW = 260.0f * scale, barH = 12.0f * scale, margin = 24.0f * scale;
    auto bar = [&](float y, float fraction, glm::vec4 color) {
        const glm::vec2 lo{margin, y};
        m_renderer.drawRect(lo - glm::vec2(2 * scale), lo + glm::vec2(barW, barH) + glm::vec2(2 * scale),
                            {0.0f, 0.0f, 0.0f, 0.55f});
        m_renderer.drawRect(lo, lo + glm::vec2(barW * std::clamp(fraction, 0.0f, 1.0f), barH), color);
    };
    const sim::ChassisDef& c = *player.chassis;
    bar(size.y - margin - barH * 2.0f - 8.0f * scale, player.hitPoints / c.hitPoints, {0.35f, 0.85f, 0.35f, 0.95f});
    bar(size.y - margin - barH, player.charge / c.capacitor, {0.3f, 0.75f, 1.0f, 0.95f});

    // Respawn countdown while destroyed.
    if (!player.alive) {
        m_renderer.drawRect({0, 0}, size, {0.15f, 0.0f, 0.0f, 0.45f});
        const float fraction = 1.0f - player.respawnTimer / c.respawnTime;
        const glm::vec2 lo{size.x * 0.35f, size.y * 0.5f};
        m_renderer.drawRect(lo, {size.x * 0.65f, lo.y + barH}, {0.0f, 0.0f, 0.0f, 0.6f});
        m_renderer.drawRect(lo, {lo.x + size.x * 0.3f * fraction, lo.y + barH}, {1.0f, 1.0f, 1.0f, 0.9f});
    }
    if (!m_mouseCaptured && !m_options.autopilot)
        m_renderer.drawRect({0, 0}, size, {0.0f, 0.0f, 0.0f, 0.35f}); // mouse released: click to resume
}

} // namespace tg::client
