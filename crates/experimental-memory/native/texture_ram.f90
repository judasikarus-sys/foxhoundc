! SPDX-License-Identifier: AGPL-3.0-only
module fox_texture_ram_engine
    use iso_c_binding
    implicit none
    private
   integer, parameter :: slots = 262144, buckets = 524288
    integer(c_int64_t), parameter :: maximum = 17179869184_c_int64_t, overhead = 256
    type, bind(c) :: entry
        integer(c_int32_t) :: key(8), size, older, newer, chain, reused
        type(c_ptr) :: payload
    end type
    type, bind(c) :: arena
        type(entry) :: entries(slots)
        integer(c_int32_t) :: index(buckets), newest, oldest, free_slot, next_slot, adaptive
        integer(c_int64_t) :: totals(6)
    end type
    type, bind(c) :: read_request
        type(c_ptr) :: key, output
        integer(c_int32_t) :: size
    end type
    interface
        function malloc(bytes) bind(c) result(p)
            import
            integer(c_size_t), value :: bytes
            type(c_ptr) :: p
        end function
        subroutine free(p) bind(c)
            import
            type(c_ptr), value :: p
        end subroutine
        function memcpy(dest, src, bytes) bind(c) result(p)
            import
            type(c_ptr), value :: dest, src
            integer(c_size_t), value :: bytes
            type(c_ptr) :: p
        end function
#ifdef FOX_TEXTURE_ASM
        integer(c_int32_t) function fox_texture_keys_equal(a, b) bind(c)
            import
            type(c_ptr), value :: a, b
        end function
#endif
    end interface
contains
    function fox_fram_create_v1(adaptive) bind(c) result(handle)
        integer(c_int32_t), value :: adaptive
        type(c_ptr) :: handle
        type(arena), pointer :: state
        integer :: err
        handle = c_null_ptr
        allocate(state, stat=err)
        if (err /= 0) return
        state%index = 0
        state%newest = 0
        state%oldest = 0
        state%free_slot = 0
        state%next_slot = 1
        state%adaptive = adaptive
        state%totals = 0
        handle = c_loc(state)
    end function

    subroutine fox_fram_destroy_v1(handle) bind(c)
        type(c_ptr), value :: handle
        type(arena), pointer :: state
        integer :: i
        call c_f_pointer(handle, state)
        i = state%newest
        do while (i /= 0)
            call free(state%entries(i)%payload)
            i = state%entries(i)%older
        end do
        deallocate(state)
    end subroutine

    integer function bucket(key)
        integer(c_int32_t), intent(in) :: key(8)
        bucket = int(iand(key(1), buckets - 1)) + 1
    end function

    subroutine unlink(state, i)
        type(arena), intent(inout) :: state
        integer, intent(in) :: i
        integer :: newer, older
        newer = state%entries(i)%newer
        older = state%entries(i)%older
        if (newer /= 0) then
            state%entries(newer)%older = older
        else
            state%newest = older
        end if
        if (older /= 0) then
            state%entries(older)%newer = newer
        else
            state%oldest = newer
        end if
    end subroutine

    subroutine touch(state, i)
        type(arena), intent(inout) :: state
        integer, intent(in) :: i
        state%entries(i)%newer = 0
        state%entries(i)%older = state%newest
        if (state%newest /= 0) state%entries(state%newest)%newer = i
        if (state%oldest == 0) state%oldest = i
        state%newest = i
    end subroutine

    subroutine evict(state, reuse_size, reused)
        type(arena), intent(inout) :: state
        integer(c_int32_t), intent(in) :: reuse_size
        type(c_ptr), intent(inout) :: reused
        integer :: i, b, cursor, previous, alternative
        i = state%oldest
        ! Past reuse predicts future demand. Under ordinary insertion pressure,
        ! give the oldest reused entry one chance against a single-use neighbor.
        if (reuse_size /= 0 .and. state%adaptive /= 0 .and. state%entries(i)%reused /= 0) then
            alternative = state%entries(i)%newer
            if (alternative /= 0) then
                if (state%entries(alternative)%reused == 0) then
                    state%entries(i)%reused = 0
                    i = alternative
                end if
            end if
        end if
        b = bucket(state%entries(i)%key)
        cursor = state%index(b)
        previous = 0
        do while (cursor /= i)
            previous = cursor
            cursor = state%entries(cursor)%chain
        end do
        if (previous == 0) then
            state%index(b) = state%entries(i)%chain
        else
            state%entries(previous)%chain = state%entries(i)%chain
        end if
        call unlink(state, i)
        if (.not. c_associated(reused) .and. state%entries(i)%size == reuse_size) then
            reused = state%entries(i)%payload
        else
            call free(state%entries(i)%payload)
        end if
        state%totals(1) = state%totals(1) - state%entries(i)%size - overhead
        state%totals(2) = state%totals(2) - 1
        state%totals(5) = state%totals(5) + 1
        state%entries(i)%chain = state%free_slot
        state%free_slot = i
    end subroutine

    integer(c_int32_t) function fox_fram_request_v1(handle, key_bytes, data, size, budget, writing) &
        bind(c) result(ok)
        type(c_ptr), value :: handle, key_bytes, data
        integer(c_int32_t), value :: size, writing
        integer(c_int64_t), value :: budget
        integer(c_int64_t) :: limit, charge
        integer(c_int32_t), target :: key(8)
        type(c_ptr) :: payload, ignored
        type(arena), pointer :: state
        integer :: b, i
       ok = 0
if (.not. c_associated(handle)) return
if (.not. c_associated(key_bytes)) return
if (.not. c_associated(data)) return
if (size <= 0_c_int32_t .or. &
    size > 2097152_c_int32_t) return
 call c_f_pointer(handle, state)
        limit = max(0_c_int64_t, min(budget, maximum - int(c_sizeof(state), c_int64_t)))
        payload = c_null_ptr
        do while (state%totals(1) > limit)
            call evict(state, 0_c_int32_t, payload)
        end do
        ignored = memcpy(c_loc(key), key_bytes, 32_c_size_t)
        b = bucket(key)
        i = state%index(b)
        do while (i /= 0)
#ifdef FOX_TEXTURE_ASM
            if (fox_texture_keys_equal(c_loc(state%entries(i)%key), c_loc(key)) /= 0) exit
#else
            if (all(state%entries(i)%key == key)) exit
#endif
            i = state%entries(i)%chain
        end do
        if (i /= 0) then
            if (state%entries(i)%size == size) then
                if (writing == 0) then
                    ignored = memcpy(data, state%entries(i)%payload, int(size, c_size_t))
                    state%entries(i)%reused = 1
                    if (i /= state%newest) then
                        call unlink(state, i)
                        call touch(state, i)
                    end if
                    state%totals(3) = state%totals(3) + 1
                end if
                ok = 1
                return
            end if
        end if
        if (writing == 0) then
            state%totals(4) = state%totals(4) + 1
            return
        end if
        if (i /= 0) return
        charge = size + overhead
        if (charge > limit) then
            state%totals(6) = state%totals(6) + 1
            return
        end if
        do while (state%totals(1) > limit - charge .or. state%totals(2) == slots)
            call evict(state, size, payload)
        end do
        if (.not. c_associated(payload)) payload = malloc(int(size, c_size_t))
        if (.not. c_associated(payload)) then
            state%totals(6) = state%totals(6) + 1
            return
        end if
        if (state%free_slot /= 0) then
            i = state%free_slot
            state%free_slot = state%entries(i)%chain
        else
            i = state%next_slot
            state%next_slot = i + 1
        end if
        ignored = memcpy(payload, data, int(size, c_size_t))
        state%entries(i)%key = key
        state%entries(i)%size = size
        state%entries(i)%reused = 0
        state%entries(i)%payload = payload
        state%entries(i)%chain = state%index(b)
        state%index(b) = i
        call touch(state, i)
        state%totals(1) = state%totals(1) + charge
        state%totals(2) = state%totals(2) + 1
        ok = 1
    end function

    integer(c_int32_t) function fox_fram_read_batch_v1(handle, requests, count, budget, statuses) &
        bind(c) result(hits)
        type(c_ptr), value :: handle
        type(read_request), intent(in) :: requests(*)
        integer(c_int32_t), value :: count
        integer(c_int64_t), value :: budget
        integer(c_int8_t), intent(out) :: statuses(*)
        integer :: i
        hits = 0
        do i = 1, count
            statuses(i) = 0
            if (.not. c_associated(requests(i)%key) .or. .not. c_associated(requests(i)%output)) cycle
            statuses(i) = int(fox_fram_request_v1(handle, requests(i)%key, requests(i)%output, &
                requests(i)%size, budget, 0_c_int32_t), c_int8_t)
            hits = hits + statuses(i)
        end do
    end function

    subroutine fox_fram_stats_v1(handle, out) bind(c)
        type(c_ptr), value :: handle
        integer(c_int64_t), intent(out) :: out(6)
        type(arena), pointer :: state
        call c_f_pointer(handle, state)
        out = state%totals
    end subroutine
end module
