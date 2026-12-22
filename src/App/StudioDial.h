#pragma once

#include <algorithm>
#include <cmath>

namespace NoxStudio
{
    // How the hand turns a dial. The first way the pointer goes says which way the dial turns: up or right for more, down or left for less.
    // Then it keeps turning as long as the pointer keeps going, also when the hand drifts to the side or goes round in a circle; only going
    // back (more than 120 degrees from the way it was going) turns the dial back.
    class DialTurn
    {
    public:
        static constexpr float kFullTurn = 160.0f; // pixels from one end of the dial to the other
        static constexpr float kFine = 0.1f;       // (Shift)

        void Begin(float unit)
        {
            *this = {};
            m_Unit = unit;
        }

        // The pointer moved by dx, dy (pixels, y down). Returns where the dial is now, 0..1.
        float Move(float dx, float dy, bool fine)
        {
            m_StepX += dx;
            m_StepY += dy;
            const float length = std::hypot(m_StepX, m_StepY);
            if (length < (m_Sign == 0 ? 3.0f : 2.0f)) // (a direction needs a few pixels; a click that shakes turns nothing)
                return m_Unit;
            const float x = m_StepX / length, y = m_StepY / length;
            m_StepX = m_StepY = 0.0f;
            if (m_Sign == 0)
            {
                m_Sign = (std::fabs(y) >= std::fabs(x) ? y < 0.0f : x > 0.0f) ? 1 : -1;
                m_WayX = x;
                m_WayY = y;
            }
            else if (x * m_WayX + y * m_WayY < -0.5f)
            {
                m_Sign = -m_Sign;
                m_WayX = x;
                m_WayY = y;
            }
            else
            {
                // The way it goes, over about the last 6 pixels.
                const float wayX = m_WayX * 6.0f + x * length, wayY = m_WayY * 6.0f + y * length;
                const float way = std::max(1.0e-3f, std::hypot(wayX, wayY));
                m_WayX = wayX / way;
                m_WayY = wayY / way;
            }
            m_Unit = std::clamp(m_Unit + static_cast<float>(m_Sign) * length * (fine ? kFine : 1.0f) / kFullTurn, 0.0f, 1.0f);
            return m_Unit;
        }

    private:
        float m_Unit = 0.0f;
        float m_StepX = 0.0f, m_StepY = 0.0f; // moved since the last step
        float m_WayX = 0.0f, m_WayY = 0.0f;   // the way it goes, length 1
        int m_Sign = 0;                       // 0: not known yet
    };
}
