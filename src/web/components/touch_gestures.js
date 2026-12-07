/**
 * @fileoverview Touch gesture handling system for yaze WASM build
 *
 * Provides comprehensive touch gesture recognition for iPad and tablet browsers.
 * Handles multi-touch gestures (pinch, pan, rotate) with gesture disambiguation,
 * drag hysteresis, pointer cancellation, dt-normalized inertial scrolling,
 * optional guarded haptics, and prefers-reduced-motion support.
 *
 * Usage:
 * Include this script in your HTML, then call YazeTouchGestures.initialize()
 * after the Emscripten Module is ready.
 */

(function(globalScope) {
  'use strict';

  const REFERENCE_FPS = 60.0;
  const MAX_DT_SECONDS = 0.05;  // 50ms cap (20fps floor) for frame-interval stability

  // Gesture types (must match TouchGesture enum in C++)
  const GestureType = {
    NONE: 0,
    TAP: 1,
    DOUBLE_TAP: 2,
    LONG_PRESS: 3,
    PAN: 4,
    PINCH_ZOOM: 5,
    ROTATE: 6
  };

  // Gesture phases (must match TouchPhase enum in C++)
  const GesturePhase = {
    BEGAN: 0,
    CHANGED: 1,
    ENDED: 2,
    CANCELLED: 3
  };

  // Configuration
  const config = {
    // Timing thresholds (milliseconds)
    tapMaxDuration: 300,
    doubleTapMaxDelay: 300,
    longPressDuration: 500,

    // Distance thresholds & drag hysteresis (pixels)
    tapMaxMovement: 20,          // Max jitter allowed for tap/long-press
    dragStartThreshold: 12,      // Min movement to start single-finger drag
    dragContinueThreshold: 2,    // Min movement to continue active drag
    panThreshold: 15,            // Min movement to start two-finger pan
    panContinueThreshold: 2,     // Min movement to continue locked pan
    pinchThreshold: 8,           // Min scale change (%) to start pinch
    pinchContinueThreshold: 1.5, // Min scale change (%) to continue locked pinch
    rotationThreshold: 0.15,     // Min angle change (radians) to start rotate
    gestureLockMargin: 1.35,     // Dominance ratio for pan vs. pinch lock

    // Feature toggles
    enablePanZoom: true,
    enableRotation: false,
    enableInertia: true,
    enableHaptics: true,

    // Inertia settings (normalized to 60Hz reference frame rate)
    inertiaDeceleration: 0.92,   // Velocity multiplier per 60Hz frame
    inertiaMinVelocity: 1.0,     // Minimum velocity (px per 60Hz frame)

    // Scale limits & detents (aligned with Overworld 0.25x..5.0x ladder)
    minZoom: 0.25,
    maxZoom: 5.0,
    zoomDetentTolerance: 0.04,

    // Touch visual feedback
    showTouchRipples: true,
    rippleDuration: 300,

    // Smoothing settings
    positionSmoothing: 0.3,      // Interpolation factor at 60Hz
    velocitySmoothing: 0.5,      // Velocity EMA factor at 60Hz

    // Edge gesture prevention (for iOS swipe-back)
    edgeGestureThreshold: 25,
    preventEdgeGestures: true,

    // Mobile-specific settings
    mobileDoubleTapZoom: true,
    mobilePanSensitivity: 1.5
  };

  // State tracking
  const state = {
    initialized: false,
    canvas: null,
    touchPoints: new Map(),
    activeTouchCount: 0,

    // Gesture recognition & disambiguation lock
    currentGesture: GestureType.NONE,
    lockedGesture: GestureType.NONE,
    gesturePhase: GesturePhase.BEGAN,
    singleFingerDragActive: false,

    // Tap detection
    lastTapTime: 0,
    lastTapPosition: { x: 0, y: 0 },
    potentialTap: false,
    potentialDoubleTap: false,
    doubleTapResetTimer: null,
    longPressTimeout: null,
    longPressDetected: false,

    // Two-finger tracking
    initialPinchDistance: 0,
    initialRotationAngle: 0,
    initialPanCenter: { x: 0, y: 0 },
    lastPanTimestamp: 0,
    currentScale: 1.0,
    rawScale: 1.0,
    currentRotation: 0.0,
    hitUnitZoomDetent: true,

    // dt-normalized inertia (velocity in px per 60Hz reference frame)
    velocityX: 0,
    velocityY: 0,
    inertiaActive: false,
    inertiaAnimationId: null,
    lastInertiaTimestamp: 0,

    // Touch start info
    touchStartTime: 0,
    touchStartPosition: { x: 0, y: 0 }
  };

  // Stored document/window handlers so shutdown() cleans up without leaks
  function preventDocumentGesture(event) {
    event.preventDefault();
  }

  function prefersReducedMotion() {
    try {
      if (typeof globalScope.matchMedia === 'function') {
        return globalScope.matchMedia('(prefers-reduced-motion: reduce)').matches;
      }
    } catch (_) {}
    return false;
  }

  function triggerHaptic(pattern) {
    if (!config.enableHaptics || prefersReducedMotion()) return;
    try {
      if (typeof navigator !== 'undefined' && typeof navigator.vibrate === 'function') {
        navigator.vibrate(pattern);
      }
    } catch (_) {
      // Ignore browser permission or unsupported vibration errors
    }
  }

  // Utility functions
  function distance(p1, p2) {
    const dx = p2.x - p1.x;
    const dy = p2.y - p1.y;
    return Math.sqrt(dx * dx + dy * dy);
  }

  function angle(p1, p2) {
    return Math.atan2(p2.y - p1.y, p2.x - p1.x);
  }

  function midpoint(p1, p2) {
    return {
      x: (p1.x + p2.x) / 2,
      y: (p1.y + p2.y) / 2
    };
  }

  function clamp(value, min, max) {
    return Math.min(Math.max(value, min), max);
  }

  function applyUnitZoomDetent(scale, tolerance) {
    const tol = typeof tolerance === 'number' ? tolerance : config.zoomDetentTolerance;
    if (!Number.isFinite(scale) || scale <= 0) return 1.0;
    const clamped = clamp(scale, config.minZoom, config.maxZoom);
    return Math.abs(clamped - 1.0) <= tol ? 1.0 : clamped;
  }

  function notifyHostZoom(scale) {
    if (typeof globalScope.setZoom === 'function') {
      try {
        globalScope.setZoom(scale, { fromTouch: true, snap: false });
        return;
      } catch (_) {}
    }
    if (typeof Module !== 'undefined' && Module) {
      try {
        if (typeof Module._SetCanvasZoom === 'function') {
          Module._SetCanvasZoom(scale);
        } else if (typeof Module.ccall === 'function') {
          Module.ccall('SetCanvasZoom', 'number', ['number'], [scale]);
        }
      } catch (_) {}
    }
  }

  function clampDeltaTime(dtSeconds) {
    if (!Number.isFinite(dtSeconds) || dtSeconds <= 0) {
      return 0;
    }
    return Math.min(dtSeconds, MAX_DT_SECONDS);
  }

  /**
   * Pure dt-normalized exponential inertia step matching 60Hz feel at any
   * refresh rate (30Hz, 60Hz, 120Hz, 144Hz, 240Hz).
   */
  function stepInertia(vx, vy, dtSeconds, deceleration, minVelocity) {
    const dt = clampDeltaTime(dtSeconds);
    const minVel = Math.max(0, minVelocity || 0);
    const speed = Math.sqrt(vx * vx + vy * vy);
    if (speed < minVel || dt <= 0) {
      return {
        dx: 0,
        dy: 0,
        vx: speed < minVel ? 0 : vx,
        vy: speed < minVel ? 0 : vy,
        active: speed >= minVel
      };
    }

    const decel = clamp(deceleration, 0.0001, 0.9999);
    const frames = dt * REFERENCE_FPS;
    const decay = Math.pow(decel, frames);
    const dispScale = (decay - 1.0) / Math.log(decel);

    const dx = vx * dispScale;
    const dy = vy * dispScale;
    const nextVx = vx * decay;
    const nextVy = vy * decay;
    const nextSpeed = Math.sqrt(nextVx * nextVx + nextVy * nextVy);
    const active = nextSpeed >= minVel;

    return {
      dx: dx,
      dy: dy,
      vx: active ? nextVx : 0,
      vy: active ? nextVy : 0,
      active: active
    };
  }

  /**
   * Pure two-finger gesture disambiguator with lock & hysteresis.
   */
  function resolveTwoFingerGesture(params) {
    const locked = params.lockedGesture || GestureType.NONE;
    const pinchPct = Math.abs((params.scaleRatio || 1.0) - 1.0) * 100.0;
    const panDist = params.panDistance || 0;
    const rotAbs = Math.abs(params.rotationDelta || 0);
    const enableRot = Boolean(params.enableRotation);

    const panStart = params.panThreshold || config.panThreshold;
    const panCont = params.panContinueThreshold || config.panContinueThreshold;
    const pinchStart = params.pinchThreshold || config.pinchThreshold;
    const pinchCont = params.pinchContinueThreshold || config.pinchContinueThreshold;
    const rotStart = params.rotationThreshold || config.rotationThreshold;
    const lockMargin = params.gestureLockMargin || config.gestureLockMargin;

    if (locked === GestureType.PINCH_ZOOM) {
      return pinchPct > pinchCont ? GestureType.PINCH_ZOOM : GestureType.NONE;
    }
    if (locked === GestureType.PAN) {
      return panDist > panCont ? GestureType.PAN : GestureType.NONE;
    }
    if (locked === GestureType.ROTATE) {
      return enableRot && rotAbs > rotStart * 0.35
        ? GestureType.ROTATE
        : GestureType.NONE;
    }

    // Unlocked: disambiguate cleanly using normalized scores
    const pinchScore = pinchStart > 0 ? pinchPct / pinchStart : 0;
    const panScore = panStart > 0 ? panDist / panStart : 0;
    const rotScore = enableRot && rotStart > 0 ? rotAbs / rotStart : 0;

    if (pinchScore > 1.0 && pinchScore >= panScore * lockMargin &&
        pinchScore >= rotScore) {
      return GestureType.PINCH_ZOOM;
    }
    if (rotScore > 1.0 && rotScore >= panScore && rotScore >= pinchScore) {
      return GestureType.ROTATE;
    }
    if (panScore > 1.0 && panScore >= pinchScore) {
      return GestureType.PAN;
    }
    if (pinchScore > 1.0) {
      return GestureType.PINCH_ZOOM;
    }
    return GestureType.NONE;
  }

  function getCanvasCoordinates(touch) {
    if (!state.canvas) return { x: 0, y: 0 };

    const rect = state.canvas.getBoundingClientRect();
    if (!rect.width || !rect.height) return { x: 0, y: 0 };
    const scaleX = state.canvas.width / rect.width;
    const scaleY = state.canvas.height / rect.height;

    return {
      x: (touch.clientX - rect.left) * scaleX,
      y: (touch.clientY - rect.top) * scaleY
    };
  }

  // Send touch event to C++
  function sendTouchEvent(type, id, x, y, pressure, timestamp) {
    if (typeof Module === 'undefined') return;

    try {
      if (typeof Module._OnTouchEvent === 'function') {
        Module._OnTouchEvent(type, id, x, y, pressure, timestamp);
      } else if (typeof Module.ccall === 'function') {
        Module.ccall('OnTouchEvent', null,
          ['number', 'number', 'number', 'number', 'number', 'number'],
          [type, id, x, y, pressure, timestamp]);
      }
    } catch (e) {
      console.warn('Failed to send touch event to C++:', e);
    }
  }

  // Send gesture event to C++
  function sendGestureEvent(type, phase, x, y, scale, rotation) {
    if (typeof Module === 'undefined') return;

    try {
      if (typeof Module._OnGestureEvent === 'function') {
        Module._OnGestureEvent(type, phase, x, y, scale, rotation);
      } else if (typeof Module.ccall === 'function') {
        Module.ccall('OnGestureEvent', null,
          ['number', 'number', 'number', 'number', 'number', 'number'],
          [type, phase, x, y, scale, rotation]);
      }
    } catch (e) {
      console.warn('Failed to send gesture event to C++:', e);
    }
  }

  // Visual feedback - touch ripple effect (skipped under prefers-reduced-motion)
  function showTouchRipple(x, y, isLongPress) {
    if (!config.showTouchRipples || !state.canvas || prefersReducedMotion()) {
      return;
    }

    const rect = state.canvas.getBoundingClientRect();
    if (!rect.width || !rect.height) return;
    const ripple = document.createElement('div');
    ripple.className = isLongPress
      ? 'yaze-touch-ripple yaze-touch-ripple-long-press'
      : 'yaze-touch-ripple';
    ripple.style.left = (x / (state.canvas.width / rect.width) + rect.left) + 'px';
    ripple.style.top = (y / (state.canvas.height / rect.height) + rect.top) + 'px';
    document.body.appendChild(ripple);

    requestAnimationFrame(() => {
      ripple.classList.add('yaze-touch-ripple-active');
    });

    setTimeout(() => {
      ripple.remove();
    }, config.rippleDuration);
  }

  function clearLongPressTimeout() {
    if (state.longPressTimeout) {
      clearTimeout(state.longPressTimeout);
      state.longPressTimeout = null;
    }
  }

  function clearDoubleTapTimer() {
    if (state.doubleTapResetTimer) {
      clearTimeout(state.doubleTapResetTimer);
      state.doubleTapResetTimer = null;
    }
  }

  function startLongPressDetection(x, y) {
    clearLongPressTimeout();

    state.longPressTimeout = setTimeout(() => {
      if (state.activeTouchCount === 1 && state.potentialTap &&
          !state.singleFingerDragActive) {
        const touches = Array.from(state.touchPoints.values());
        if (touches.length === 1) {
          const movement = distance(touches[0].current, touches[0].start);
          if (movement <= config.tapMaxMovement) {
            state.longPressDetected = true;
            state.potentialTap = false;
            state.currentGesture = GestureType.LONG_PRESS;
            state.lockedGesture = GestureType.LONG_PRESS;
            state.gesturePhase = GesturePhase.BEGAN;

            showTouchRipple(x, y, true);
            triggerHaptic(12);
            sendGestureEvent(GestureType.LONG_PRESS, GesturePhase.BEGAN, x, y, 1.0, 0.0);
          }
        }
      }
    }, config.longPressDuration);
  }

  // dt-normalized inertia loop with frame-interval clamping
  function processInertia(nowMs) {
    if (!state.inertiaActive) return;
    if (prefersReducedMotion()) {
      stopInertia();
      return;
    }

    const now = typeof nowMs === 'number' ? nowMs : performance.now();
    const dt = state.lastInertiaTimestamp > 0
      ? clampDeltaTime((now - state.lastInertiaTimestamp) / 1000.0)
      : 1.0 / REFERENCE_FPS;
    state.lastInertiaTimestamp = now;

    const result = stepInertia(
      state.velocityX,
      state.velocityY,
      dt,
      config.inertiaDeceleration,
      config.inertiaMinVelocity
    );

    if (result.dx !== 0 || result.dy !== 0) {
      state.initialPanCenter.x += result.dx;
      state.initialPanCenter.y += result.dy;
      sendGestureEvent(
        GestureType.PAN,
        GesturePhase.CHANGED,
        state.initialPanCenter.x,
        state.initialPanCenter.y,
        1.0,
        0.0
      );
    }

    state.velocityX = result.vx;
    state.velocityY = result.vy;

    if (!result.active) {
      stopInertia();
      return;
    }

    state.inertiaAnimationId = requestAnimationFrame(processInertia);
  }

  function stopInertia() {
    state.inertiaActive = false;
    state.lastInertiaTimestamp = 0;
    if (state.inertiaAnimationId) {
      cancelAnimationFrame(state.inertiaAnimationId);
      state.inertiaAnimationId = null;
    }
  }

  function getFirstTwoTouches() {
    const touches = Array.from(state.touchPoints.values());
    return [touches[0] || null, touches[1] || null];
  }

  function isTouchNearEdge(touch) {
    if (!config.preventEdgeGestures) return false;
    const threshold = config.edgeGestureThreshold;
    return touch.clientX < threshold ||
           touch.clientX > globalScope.innerWidth - threshold;
  }

  // Unified pointer/touch/Esc cancellation
  function cancelActiveGestures(event) {
    clearLongPressTimeout();
    clearDoubleTapTimer();
    stopInertia();

    const timestamp = (event && typeof event.timeStamp === 'number')
      ? event.timeStamp / 1000.0
      : (typeof performance !== 'undefined' ? performance.now() / 1000.0 : 0);

    if (event && event.changedTouches) {
      for (let i = 0; i < event.changedTouches.length; i++) {
        const touch = event.changedTouches[i];
        const pos = getCanvasCoordinates(touch);
        sendTouchEvent(3, touch.identifier, pos.x, pos.y, touch.force || 1.0, timestamp);
        state.touchPoints.delete(touch.identifier);
      }
    }

    // Cancel any remaining active touches so C++ state matches cleanly
    for (const [id, touchData] of state.touchPoints.entries()) {
      sendTouchEvent(
        3,
        id,
        touchData.current.x,
        touchData.current.y,
        touchData.pressure || 1.0,
        timestamp
      );
    }
    state.touchPoints.clear();

    const prevGesture = state.currentGesture;
    state.activeTouchCount = 0;
    state.potentialTap = false;
    state.potentialDoubleTap = false;
    state.longPressDetected = false;
    state.singleFingerDragActive = false;
    state.lockedGesture = GestureType.NONE;
    state.velocityX = 0;
    state.velocityY = 0;

    if (prevGesture !== GestureType.NONE) {
      state.gesturePhase = GesturePhase.CANCELLED;
      sendGestureEvent(
        prevGesture,
        GesturePhase.CANCELLED,
        state.initialPanCenter.x,
        state.initialPanCenter.y,
        state.currentScale,
        state.currentRotation
      );
      state.currentGesture = GestureType.NONE;
    }
  }

  // Handle touch start
  function handleTouchStart(event) {
    if (config.preventEdgeGestures) {
      for (let i = 0; i < event.touches.length; i++) {
        if (isTouchNearEdge(event.touches[i])) {
          event.preventDefault();
          break;
        }
      }
    }

    event.preventDefault();
    // Preserve continuous velocity into a new pan if user catches coasting scroll
    const priorVx = state.inertiaActive ? state.velocityX : 0;
    const priorVy = state.inertiaActive ? state.velocityY : 0;
    stopInertia();

    const timestamp = event.timeStamp / 1000.0;

    for (let i = 0; i < event.changedTouches.length; i++) {
      const touch = event.changedTouches[i];
      const pos = getCanvasCoordinates(touch);

      state.touchPoints.set(touch.identifier, {
        id: touch.identifier,
        start: { ...pos },
        current: { ...pos },
        previous: { ...pos },
        pressure: touch.force || 1.0,
        timestamp: timestamp
      });

      sendTouchEvent(0, touch.identifier, pos.x, pos.y, touch.force || 1.0, timestamp);
    }

    state.activeTouchCount = state.touchPoints.size;

    if (state.activeTouchCount === 1) {
      const touch = state.touchPoints.values().next().value;
      state.touchStartTime = timestamp;
      state.touchStartPosition = { ...touch.start };
      state.potentialTap = true;
      state.longPressDetected = false;
      state.singleFingerDragActive = false;
      state.lockedGesture = GestureType.NONE;
      state.velocityX = 0;
      state.velocityY = 0;

      startLongPressDetection(touch.start.x, touch.start.y);
    }

    if (state.activeTouchCount >= 2) {
      clearLongPressTimeout();
      state.potentialTap = false;
      state.longPressDetected = false;
      state.singleFingerDragActive = false;
      state.lockedGesture = GestureType.NONE;

      const [t1, t2] = getFirstTwoTouches();
      if (t1 && t2) {
        state.initialPinchDistance = distance(t1.current, t2.current);
        state.initialRotationAngle = angle(t1.current, t2.current);
        state.initialPanCenter = midpoint(t1.current, t2.current);
        state.lastPanTimestamp = timestamp;
        state.currentScale = 1.0;
        state.currentRotation = 0.0;
        state.hitUnitZoomDetent = false;
        state.velocityX = priorVx;
        state.velocityY = priorVy;
      }
    }
  }

  function smoothPosition(current, target, factor) {
    return {
      x: current.x + (target.x - current.x) * factor,
      y: current.y + (target.y - current.y) * factor
    };
  }

  // Handle touch move
  function handleTouchMove(event) {
    event.preventDefault();

    const timestamp = event.timeStamp / 1000.0;
    const rawDt = state.lastPanTimestamp > 0
      ? timestamp - state.lastPanTimestamp
      : 1.0 / REFERENCE_FPS;
    const dt = clampDeltaTime(rawDt) || (1.0 / REFERENCE_FPS);
    const smoothFactor = 1.0 - Math.pow(
      1.0 - clamp(config.positionSmoothing, 0.05, 1.0),
      dt * REFERENCE_FPS
    );

    for (let i = 0; i < event.changedTouches.length; i++) {
      const touch = event.changedTouches[i];
      const touchData = state.touchPoints.get(touch.identifier);

      if (touchData) {
        const rawPos = getCanvasCoordinates(touch);
        const smoothedPos = smoothPosition(touchData.current, rawPos, smoothFactor);

        touchData.previous = { ...touchData.current };
        touchData.current = smoothedPos;
        touchData.rawCurrent = rawPos;
        touchData.pressure = touch.force || 1.0;

        sendTouchEvent(1, touch.identifier, smoothedPos.x, smoothedPos.y, touch.force || 1.0, timestamp);
      }
    }

    // Single-finger drag start/continue hysteresis
    if (state.activeTouchCount === 1) {
      const touch = state.touchPoints.values().next().value;
      if (touch) {
        const totalMovement = distance(touch.current, touch.start);
        if (!state.singleFingerDragActive &&
            totalMovement > config.dragStartThreshold) {
          state.singleFingerDragActive = true;
          clearLongPressTimeout();
          state.potentialTap = false;
        } else if (state.potentialTap && totalMovement > config.tapMaxMovement) {
          clearLongPressTimeout();
          state.potentialTap = false;
        }
      }
    }

    // Two-finger disambiguated gestures with lock & hysteresis
    if (state.activeTouchCount >= 2 && config.enablePanZoom) {
      const [t1, t2] = getFirstTwoTouches();
      if (!t1 || !t2) return;

      const currentDistance = distance(t1.current, t2.current);
      const currentAngle = angle(t1.current, t2.current);
      const currentCenter = midpoint(t1.current, t2.current);

      const scaleRatio = state.initialPinchDistance > 0
        ? currentDistance / state.initialPinchDistance
        : 1.0;

      let rotationDelta = currentAngle - state.initialRotationAngle;
      while (rotationDelta > Math.PI) rotationDelta -= 2 * Math.PI;
      while (rotationDelta < -Math.PI) rotationDelta += 2 * Math.PI;

      const panDistance = distance(currentCenter, state.initialPanCenter);

      const gestureType = resolveTwoFingerGesture({
        lockedGesture: state.lockedGesture,
        scaleRatio: scaleRatio,
        panDistance: panDistance,
        rotationDelta: rotationDelta,
        enableRotation: config.enableRotation,
        panThreshold: config.panThreshold,
        panContinueThreshold: config.panContinueThreshold,
        pinchThreshold: config.pinchThreshold,
        pinchContinueThreshold: config.pinchContinueThreshold,
        rotationThreshold: config.rotationThreshold,
        gestureLockMargin: config.gestureLockMargin
      });

      if (gestureType !== GestureType.NONE) {
        const wasLocked = state.lockedGesture === gestureType;
        if (!wasLocked) {
          state.lockedGesture = gestureType;
          triggerHaptic(6);
        }

        if (gestureType === GestureType.PINCH_ZOOM) {
          const prevScale = state.currentScale;
          state.rawScale = clamp(
            state.rawScale * scaleRatio,
            config.minZoom,
            config.maxZoom
          );
          const nearUnit = Math.abs(state.rawScale - 1.0) <= config.zoomDetentTolerance;
          state.currentScale = nearUnit ? 1.0 : state.rawScale;
          if (nearUnit && !state.hitUnitZoomDetent &&
              Math.abs(prevScale - 1.0) > config.zoomDetentTolerance) {
            state.hitUnitZoomDetent = true;
            triggerHaptic(8);
          } else if (!nearUnit) {
            state.hitUnitZoomDetent = false;
          }
          notifyHostZoom(state.currentScale);
          state.initialPinchDistance = currentDistance;
        } else if (gestureType === GestureType.ROTATE) {
          state.currentRotation += rotationDelta;
          state.initialRotationAngle = currentAngle;
        } else if (gestureType === GestureType.PAN) {
          const stepDx = currentCenter.x - state.initialPanCenter.x;
          const stepDy = currentCenter.y - state.initialPanCenter.y;
          const invFrames = 1.0 / (dt * REFERENCE_FPS);
          const rawVx = stepDx * invFrames;
          const rawVy = stepDy * invFrames;

          const velAlpha = 1.0 - Math.pow(
            1.0 - clamp(config.velocitySmoothing, 0.05, 1.0),
            dt * REFERENCE_FPS
          );
          state.velocityX = state.velocityX * (1.0 - velAlpha) + rawVx * velAlpha;
          state.velocityY = state.velocityY * (1.0 - velAlpha) + rawVy * velAlpha;

          state.initialPanCenter = { ...currentCenter };
        }

        state.lastPanTimestamp = timestamp;
        const phase = state.currentGesture === gestureType
          ? GesturePhase.CHANGED
          : GesturePhase.BEGAN;

        state.currentGesture = gestureType;
        state.gesturePhase = phase;

        sendGestureEvent(
          gestureType,
          phase,
          currentCenter.x,
          currentCenter.y,
          scaleRatio,
          rotationDelta
        );
      } else if (state.lockedGesture === GestureType.PAN) {
        // Sub-threshold pause while fingers stay down: decay stored velocity
        // so pausing before lift does not fire a stale fling.
        state.velocityX *= 0.5;
        state.velocityY *= 0.5;
        state.lastPanTimestamp = timestamp;
      }
    }
  }

  // Handle touch end
  function handleTouchEnd(event) {
    event.preventDefault();
    clearLongPressTimeout();

    const timestamp = event.timeStamp / 1000.0;

    for (let i = 0; i < event.changedTouches.length; i++) {
      const touch = event.changedTouches[i];
      const pos = getCanvasCoordinates(touch);
      sendTouchEvent(2, touch.identifier, pos.x, pos.y, touch.force || 1.0, timestamp);
      state.touchPoints.delete(touch.identifier);
    }

    const prevTouchCount = state.activeTouchCount;
    state.activeTouchCount = state.touchPoints.size;

    // Handle tap detection
    if (state.activeTouchCount === 0 && prevTouchCount === 1) {
      if (state.potentialTap && !state.longPressDetected &&
          !state.singleFingerDragActive) {
        const duration = timestamp - state.touchStartTime;

        if (duration <= config.tapMaxDuration / 1000.0) {
          const timeSinceLastTap = timestamp - state.lastTapTime;

          if (state.potentialDoubleTap &&
              timeSinceLastTap <= config.doubleTapMaxDelay / 1000.0) {
            state.currentGesture = GestureType.DOUBLE_TAP;
            state.gesturePhase = GesturePhase.ENDED;
            state.potentialDoubleTap = false;
            clearDoubleTapTimer();

            showTouchRipple(state.touchStartPosition.x, state.touchStartPosition.y, false);
            triggerHaptic([8, 20, 8]);
            if (config.mobileDoubleTapZoom) {
              if (Math.abs(state.currentScale - 1.0) > 0.05) {
                api.resetZoom({ notifyHost: true });
              } else {
                api.setScale(2.0, { notifyHost: true });
              }
            }
            sendGestureEvent(
              GestureType.DOUBLE_TAP,
              GesturePhase.ENDED,
              state.touchStartPosition.x,
              state.touchStartPosition.y,
              state.currentScale,
              0.0
            );
          } else {
            state.currentGesture = GestureType.TAP;
            state.gesturePhase = GesturePhase.ENDED;
            state.lastTapTime = timestamp;
            state.lastTapPosition = { ...state.touchStartPosition };
            state.potentialDoubleTap = true;

            showTouchRipple(state.touchStartPosition.x, state.touchStartPosition.y, false);
            sendGestureEvent(
              GestureType.TAP,
              GesturePhase.ENDED,
              state.touchStartPosition.x,
              state.touchStartPosition.y,
              1.0,
              0.0
            );
          }
        }
      }

      state.potentialTap = false;
      state.singleFingerDragActive = false;
    }

    // Handle two-finger gesture end (when dropping below 2 touches)
    if (state.activeTouchCount < 2 && prevTouchCount >= 2) {
      if (state.currentGesture === GestureType.PAN ||
          state.currentGesture === GestureType.PINCH_ZOOM ||
          state.currentGesture === GestureType.ROTATE) {
        sendGestureEvent(
          state.currentGesture,
          GesturePhase.ENDED,
          state.initialPanCenter.x,
          state.initialPanCenter.y,
          state.currentScale,
          state.currentRotation
        );

        // Launch dt-normalized inertia for pan gesture if reduced motion is off
        if (state.currentGesture === GestureType.PAN &&
            config.enableInertia &&
            !prefersReducedMotion() &&
            state.activeTouchCount === 0) {
          const velocityMag = Math.sqrt(
            state.velocityX * state.velocityX +
            state.velocityY * state.velocityY
          );

          if (velocityMag >= config.inertiaMinVelocity) {
            state.inertiaActive = true;
            state.lastInertiaTimestamp = performance.now();
            state.inertiaAnimationId = requestAnimationFrame(processInertia);
          }
        }

        state.rawScale = state.currentScale;
        state.currentGesture = GestureType.NONE;
      }
      state.lockedGesture = GestureType.NONE;
    }

    if (state.potentialDoubleTap) {
      clearDoubleTapTimer();
      state.doubleTapResetTimer = setTimeout(() => {
        state.potentialDoubleTap = false;
        state.doubleTapResetTimer = null;
      }, config.doubleTapMaxDelay);
    }

    if (state.longPressDetected && state.activeTouchCount === 0) {
      sendGestureEvent(
        GestureType.LONG_PRESS,
        GesturePhase.ENDED,
        state.touchStartPosition.x,
        state.touchStartPosition.y,
        1.0,
        0.0
      );
      state.longPressDetected = false;
      state.currentGesture = GestureType.NONE;
      state.lockedGesture = GestureType.NONE;
    }
  }

  function handleTouchCancel(event) {
    event.preventDefault();
    cancelActiveGestures(event);
  }

  function handlePointerCancel(event) {
    if (state.activeTouchCount > 0 || state.currentGesture !== GestureType.NONE ||
        state.inertiaActive) {
      cancelActiveGestures(event);
    }
  }

  function handleKeyDown(event) {
    if (event.key === 'Escape' &&
        (state.activeTouchCount > 0 || state.currentGesture !== GestureType.NONE ||
         state.inertiaActive)) {
      cancelActiveGestures(event);
    }
  }

  // Public API
  const api = {
    initialize: function() {
      if (state.initialized) {
        console.warn('YazeTouchGestures already initialized');
        return;
      }

      if (typeof document === 'undefined') return;
      state.canvas = document.getElementById('canvas');
      if (!state.canvas) {
        console.error('Canvas element not found for touch handling');
        return;
      }

      state.canvas.style.touchAction = 'none';
      state.canvas.style.userSelect = 'none';
      state.canvas.style.webkitUserSelect = 'none';
      state.canvas.style.webkitTouchCallout = 'none';

      state.canvas.addEventListener('touchstart', handleTouchStart, { passive: false });
      state.canvas.addEventListener('touchmove', handleTouchMove, { passive: false });
      state.canvas.addEventListener('touchend', handleTouchEnd, { passive: false });
      state.canvas.addEventListener('touchcancel', handleTouchCancel, { passive: false });
      state.canvas.addEventListener('pointercancel', handlePointerCancel);
      globalScope.addEventListener('keydown', handleKeyDown);

      document.addEventListener('gesturestart', preventDocumentGesture, { passive: false });
      document.addEventListener('gesturechange', preventDocumentGesture, { passive: false });
      document.addEventListener('gestureend', preventDocumentGesture, { passive: false });

      state.initialized = true;
      console.log('YazeTouchGestures initialized');
    },

    shutdown: function() {
      if (!state.initialized) return;

      if (state.canvas) {
        state.canvas.removeEventListener('touchstart', handleTouchStart);
        state.canvas.removeEventListener('touchmove', handleTouchMove);
        state.canvas.removeEventListener('touchend', handleTouchEnd);
        state.canvas.removeEventListener('touchcancel', handleTouchCancel);
        state.canvas.removeEventListener('pointercancel', handlePointerCancel);
      }

      if (typeof globalScope.removeEventListener === 'function') {
        globalScope.removeEventListener('keydown', handleKeyDown);
      }
      if (typeof document !== 'undefined') {
        document.removeEventListener('gesturestart', preventDocumentGesture);
        document.removeEventListener('gesturechange', preventDocumentGesture);
        document.removeEventListener('gestureend', preventDocumentGesture);
      }

      stopInertia();
      clearLongPressTimeout();
      clearDoubleTapTimer();
      state.touchPoints.clear();
      state.initialized = false;

      console.log('YazeTouchGestures shutdown');
    },

    getConfig: function() {
      return { ...config };
    },

    setConfig: function(newConfig) {
      Object.assign(config, newConfig);
    },

    getState: function() {
      return {
        initialized: state.initialized,
        activeTouchCount: state.activeTouchCount,
        currentGesture: state.currentGesture,
        lockedGesture: state.lockedGesture,
        gesturePhase: state.gesturePhase,
        singleFingerDragActive: state.singleFingerDragActive,
        currentScale: state.currentScale,
        currentRotation: state.currentRotation,
        velocityX: state.velocityX,
        velocityY: state.velocityY,
        inertiaActive: state.inertiaActive
      };
    },

    isTouchActive: function() {
      return state.activeTouchCount > 0;
    },

    cancel: function() {
      cancelActiveGestures(null);
    },

    setScale: function(scale, options) {
      const opts = options || {};
      const next = opts.snapDetent
        ? applyUnitZoomDetent(scale, config.zoomDetentTolerance)
        : clamp(Number.isFinite(scale) && scale > 0 ? scale : 1.0, config.minZoom, config.maxZoom);
      state.currentScale = next;
      state.rawScale = next;
      state.hitUnitZoomDetent = Math.abs(next - 1.0) <= config.zoomDetentTolerance;
      if (opts.notifyHost) {
        notifyHostZoom(next);
      }
      return state.currentScale;
    },

    resetZoom: function(options) {
      const opts = options || {};
      state.currentScale = 1.0;
      state.rawScale = 1.0;
      state.currentRotation = 0.0;
      state.hitUnitZoomDetent = true;
      if (opts.notifyHost) {
        if (typeof globalScope.resetZoom === 'function') {
          try {
            globalScope.resetZoom({ fromTouch: true });
          } catch (_) {
            notifyHostZoom(1.0);
          }
        } else {
          notifyHostZoom(1.0);
        }
      }
      return state.currentScale;
    },

    reset: function() {
      stopInertia();
      clearLongPressTimeout();
      clearDoubleTapTimer();
      state.touchPoints.clear();
      state.activeTouchCount = 0;
      state.currentGesture = GestureType.NONE;
      state.lockedGesture = GestureType.NONE;
      state.gesturePhase = GesturePhase.BEGAN;
      state.singleFingerDragActive = false;
      state.potentialTap = false;
      state.potentialDoubleTap = false;
      state.longPressDetected = false;
      state.currentScale = 1.0;
      state.rawScale = 1.0;
      state.currentRotation = 0.0;
      state.velocityX = 0;
      state.velocityY = 0;
      state.hitUnitZoomDetent = true;
    },

    // Pure helpers exported for deterministic unit verification
    stepInertia: stepInertia,
    resolveTwoFingerGesture: resolveTwoFingerGesture,
    applyUnitZoomDetent: applyUnitZoomDetent,
    clampDeltaTime: clampDeltaTime,
    prefersReducedMotion: prefersReducedMotion,

    // Constants for external use
    GestureType: GestureType,
    GesturePhase: GesturePhase,
    MAX_DT_SECONDS: MAX_DT_SECONDS
  };

  if (typeof globalScope !== 'undefined') {
    globalScope.YazeTouchGestures = api;
  }

  if (typeof module !== 'undefined' && module.exports) {
    module.exports = api;
  }

  // Auto-initialize when Module is ready (if loading order allows)
  if (typeof Module !== 'undefined' && Module.onRuntimeInitialized) {
    const originalOnRuntimeInitialized = Module.onRuntimeInitialized;
    Module.onRuntimeInitialized = function() {
      originalOnRuntimeInitialized.call(Module);
      if (typeof requestAnimationFrame === 'function') {
        requestAnimationFrame(() => {
          api.initialize();
        });
      }
    };
  }

})(typeof window !== 'undefined' ? window : globalThis);
